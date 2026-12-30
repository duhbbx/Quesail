#pragma once
#include "parsed_program.hpp"
#include "quesail/sql/cst/parser_events.hpp"
#include "mysql_json_functions.hpp"
#include <array>
#include <map>
#include <stdexcept>
#include <unordered_set>
namespace quesail::sql::compiler {
struct SqlServerJsonSyntax;
struct SqlServerJsonScalar;
class ScriptContext;
enum class SqlServerMethodOwner;
// An unfinished delimited identifier is recoverable at the editor caret.
// Its opening byte comes from the active lexer mode, never from error text.
std::optional<std::size_t> lex(Compilation &compilation, bool opaqueComments = false,
                               bool recoverSymbols = false);
inline constexpr std::string_view oracleCursorAttributes[] = {"FOUND", "ISOPEN", "NOTFOUND", "ROWCOUNT"};
inline constexpr std::string_view oracleBulkExceptionFields[] = {"ERROR_INDEX", "ERROR_CODE"};
bool isOracleCursorAttribute(std::string_view);
inline bool oracleBulkCursorAttribute(std::string_view value) {
  return value == "BULK_ROWCOUNT" || value == "BULK_EXCEPTIONS.COUNT" ||
         value == "BULK_EXCEPTIONS.ERROR_INDEX" || value == "BULK_EXCEPTIONS.ERROR_CODE";
}
inline std::string_view oracleExceptionStatusName(const std::vector<std::string> &name) {
  if (name.empty() || name.size() > 3 ||
      (name.size() >= 2 && name[name.size() - 2] != "STANDARD") ||
      (name.size() == 3 && name.front() != "SYS"))
    return {};
  return name.back() == "SQLCODE" || name.back() == "SQLERRM" ? std::string_view(name.back()) : std::string_view{};
}
inline constexpr std::size_t damengModuleParameterLimit = 2100;
inline bool damengOutputSignature(const RoutineDefinition &routine) {
  if (routine.parameters)
    for (const auto &parameter : *routine.parameters)
      if (parameter.outputOnly || parameter.damengMode.value_or(ParameterMode::In) != ParameterMode::In)
        return true;
  return false;
}
// DMSQL module invocation discards a scalar function's return value.
// Constructors and row sources are not standalone module signatures.
inline bool damengModuleFunction(const RoutineDefinition &routine) {
  return !routine.procedure && !routine.oracleRecordType && !routine.oracleAssociativeType &&
         !routine.oracleSqlMacro && !routine.tableResult &&
         (routine.kind == RoutineKind::Scalar || routine.kind == RoutineKind::Unknown);
}
inline bool isOracleSequenceMember(std::string_view name) {
  return name == "NEXTVAL" || name == "CURRVAL";
}
inline bool oracleSchemaQualifiedRelation(const ModelTable &table, const std::vector<std::string> &qualifier) {
  if (qualifier.size() != 2 || table.name.empty() || table.query || table.pseudo) return false;
  const auto &relation = table.alias.empty() ? table.name.back() : table.alias;
  if (qualifier.back() != relation) return false;
  if (table.name.size() >= 2) return qualifier.front() == table.name[table.name.size() - 2];
  return table.definition && !table.definition->schema.empty() && qualifier.front() == table.definition->schema;
}
// Resolve an omitted schema against the target database's own search
// path. An empty result means that a lookup would only be a guess.
std::vector<std::string> sqlServerRelationCatalogName(std::vector<std::string>,
                                                     const NameResolutionContext &,
                                                     const CatalogSnapshot * = nullptr);
std::optional<Diagnostic> validateVirtualTableArgument(std::string_view, std::function<bool()> shouldStop);
std::optional<Diagnostic> copyOptionError(const ModelCopy &, SourceRange = {});
void collectDdlExpressions(const ModelDdl &, std::vector<ExprId> &);
std::optional<Diagnostic> applyTableAlterations(
    TableDefinition &, const ModelDdl &, DialectProfile,
    const std::function<bool(std::string_view, std::string_view)> &columnNameEquals);
ModelDdl lowerDdl(const Compilation &, StatementKind, const ModelDdl &,
                  const std::unordered_map<ExprId, ExprId> &);
void validateTablePartition(Compilation &, const ModelStatement &,
                            const BasicTablePartition<std::string> &, const TableDefinition * = nullptr);
void validatePartitionAlterBounds(Compilation &, const ModelStatement &);
void validateSqlServerStatisticsOptions(Compilation &, const std::vector<SqlServerStatisticsOption> &, bool create, bool filtered = false);
void validatePostgresStatistics(Compilation &, const ModelStatement &);
inline int clickHouseDecimalPrecision(std::string_view name) {
  if (name == "Decimal32") return 9;
  if (name == "Decimal64") return 18;
  if (name == "Decimal128") return 38;
  if (name == "Decimal256") return 76;
  if (name == "Decimal512") return 153;
  return 0;
}
std::optional<SqlType> parseClickHouseCatalogType(Compilation &);
SqlType lowerClickHouseType(const ClickHouseSettings::Value &, std::size_t depth,
                            const std::function<void(std::size_t)> &visit);
void validateClickHouseFill(Compilation &, const ModelStatement &);
void lowerAndAnalyze(Compilation &, ParsedProgram &&, const CatalogSnapshot *, const NameResolutionContext &);
std::vector<std::size_t> relationLeaves(const ModelStatement &, RelationId,
                                       const std::function<void()> &checkCancellation);
void validateModelSemantics(Compilation &, const std::vector<QueryId> &bindingOrder);
void validateShardLayouts(Compilation &);
void validateSingleStoreLayouts(Compilation &);
TableDefinition drillCommandOutput(DrillCommandKind);
inline bool usesPartialCtasNames(SqlExtension extension) {
  return isGreenplumFamily(extension) || isFireboltFamily(extension);
}
void validateFireboltTable(Compilation &, const ModelStatement &, const TableDefinition *, const CatalogSnapshot *);
void validateSynapseLayout(Compilation &, const ModelStatement &, const TableDefinition *);
void setFabricWarehouseNamePolicy(NameResolutionContext &, const LanguageOptions &, const CatalogSnapshot *);
void validateFabricWarehouseTable(Compilation &, const ModelStatement &, const TableDefinition *);
bool fabricWarehousePersistable(const SqlType &);
std::optional<Diagnostic> alterFabricWarehouseTable(TableDefinition &, const ModelStatement &, const CatalogSnapshot &);
void validateGreenplumTable(Compilation &, const ModelStatement &);
TypeResolution resolveSapIqType(const BasicTypeSpec<std::vector<std::string>> &, TypeUse);
void validateSapIqIndex(Compilation &, const ModelStatement &);
void validateAuroraDsqlStorage(Compilation &);
void validateCouchbaseSqlPagination(Compilation &);
void validateCouchbaseInserts(Compilation &);
void validateCouchbaseNamespace(Compilation &, const ModelStatement &);
void validateCouchbaseIndex(Compilation &, const ModelStatement &);
std::shared_ptr<const VitessRoutingTarget> lowerVitessTarget(Compilation &, const VitessRoutingTarget &);
void validateVitessBinds(Compilation &);
void validateVitessSequence(Compilation &, const ModelStatement &, bool innerQuery);
std::optional<Diagnostic> declareAuroraDsqlConstraints(TableDefinition &, const ModelDdl &);
std::optional<Diagnostic> applyAuroraDsqlTableChanges(TableDefinition &, const ModelDdl &);
void validateYellowbrickLayout(Compilation &, ModelStatement &, TableDefinition);
void validateYellowbrickPartitions(Compilation &, const ModelStatement &, const TableDefinition &);
void validateDrillCtas(Compilation &, const ModelStatement &, const TableDefinition &);
struct ParsedDrillQuotingChange {
  DrillQuotingChange command;
  std::size_t next = 0;
  std::optional<Diagnostic> error;
};
std::optional<ParsedDrillQuotingChange> parseDrillQuotingChange(
    Compilation &, const std::vector<Token> &, std::size_t begin, std::size_t end);
const char *drillQuoteName(DrillIdentifierQuote);
void validateAthenaCtas(Compilation &, const ModelStatement &, const TableDefinition &);
void validateAthenaTable(Compilation &, const ModelDdl &);
void validateAthenaPartitionChange(Compilation &, const ModelStatement &, const CatalogSnapshot *);
std::shared_ptr<const AthenaCatalogLayout> athenaCatalogLayout(const ModelStatement &);
bool athenaS3Location(std::string_view);
bool athenaManagedIcebergCatalog(std::string_view);
bool athenaIcebergTransformType(std::string_view, const SqlType &);
void validateAthenaUnload(Compilation &, const ModelStatement &, const TableDefinition &);
void validateCrateTable(Compilation &, const ModelStatement &);
SqlType inferCrateDbSubscript(Compilation &, const ModelStatement &, const ModelExpression &,
                             const std::vector<SqlType> &);
void validateHologresDdl(Compilation &, const ModelStatement &, const TableDefinition *);
void validateMonetDbDdl(Compilation &, const ModelStatement &, const TableDefinition *, const CatalogSnapshot *);
void validateYdbTable(Compilation &, const ModelStatement &, const TableDefinition *);
void declareYdbIndexes(TableDefinition &, const ModelDdl &);
std::optional<Diagnostic> applyYdbIndexChanges(TableDefinition &, const ModelDdl &);
void validateYdbNumericLiterals(Compilation &);
void validateQuestDbTimeJoins(Compilation &, const std::vector<QueryId> &);
std::string_view exasolProjectionName(const ModelProjection &, const ModelExpression &);
void bindExasolLocalAliases(Compilation &, ModelStatement &);
void validateCnosDbDdl(Compilation &, const ModelStatement &);
std::optional<Diagnostic> validateCnosDbTableAlteration(const TableDefinition &, const ModelDdl &);
void validateSpannerDdl(Compilation &, ModelStatement &, const TableDefinition *, const CatalogSnapshot *);
void validateSpannerViewQuery(Compilation &, ModelStatement &);
void validateSpannerChangeReads(Compilation &);
SqlType spannerChangeReadArgumentType(Dialect, SpannerReadArgument);
TableDefinition spannerChangeReadShape(const ModelTable &, Dialect);
void validateSpannerGoogleTable(Compilation &, const ModelDdl &);
std::optional<TableDefinition> findSpannerGoogleRelation(const CatalogSnapshot &,
    const NameResolutionContext &, const std::vector<std::string> &, const std::function<void()> &check);
ModelSpannerStream lowerSpannerChangeStream(Compilation &, const ModelSpannerStream &,
                                           const NameResolutionContext &, const CatalogSnapshot *);
void validateRedshiftSuperCall(Compilation &, const ModelStatement &, const ModelExpression &,
                               std::string_view, const std::vector<SqlType> &);
bool possibleSpannerTtlColumn(const SqlType *);
std::optional<Diagnostic> checkSpannerTtl(const TableDefinition &, const BasicSpannerTtl<std::string> &);
std::optional<Diagnostic> checkSpannerTtlColumnChange(
    const TableDefinition &, const BasicAlterAction<std::string, std::vector<std::string>> &, Dialect);
std::optional<Diagnostic> checkSpannerGeneratedColumnChange(
    const TableDefinition &, const BasicAlterAction<std::string, std::vector<std::string>> &);
void updateSpannerGeneratedDependencies(TableDefinition &, const ModelStatement &);
void rememberOracleTableConstraints(TableDefinition &, const ModelDdl &);
std::optional<Diagnostic> propagatePostgresColumnAddition(TableDefinition &, const TableDefinition &,
    std::size_t previousWidth, SourceRange);
std::optional<Diagnostic> propagatePostgresColumnRename(TableDefinition &, const std::string &, const std::string &,
    SourceRange);
std::optional<Diagnostic> mergePostgresInheritedColumns(TableDefinition &,
    const BasicPgInheritance<std::vector<std::string>> &, const CatalogSnapshot *,
    const NameResolutionContext &, const std::function<void()> &check = {});
std::optional<Diagnostic> alterOracleTableConstraints(TableDefinition &, const ModelDdl &, bool dameng);
void validateGBase8sLayouts(Compilation &);
void validateIoTDbTree(Compilation &, const ModelStatement &, const ModelStatement &);
void validateXuguPartitions(Compilation &);
void validateGoldenDistribution(Compilation &);
void validateSunDbLayouts(Compilation &);
void validateVastbaseLayouts(Compilation &);
void validateFlinkLayouts(Compilation &);
void validateCqlSemantics(Compilation &);
void validateDruidIngestion(Compilation &, ModelStatement &, const ModelStatement &, const TableDefinition &);
void validateDruidOverwrite(Compilation &, ModelStatement &);
void validatePinotRequest(Compilation &, QueryId root);
void validateCubrid(Compilation &, QueryId root, const ScriptContext &);
bool isAlloyDbVectorDistance(std::string_view);
bool isAlloyDbVector(const SqlType &);
std::optional<std::uint64_t> alloyDbVectorLiteralSize(Compilation &, const std::string &);
void validateAlloyDbIndex(Compilation &, ModelStatement &);
void validateNetezza(Compilation &, const ModelStatement &, const ScriptContext &);
void validateNetezzaTimeTravel(Compilation &);
bool validateSnowflakeSnapshotExpression(Compilation &, ModelStatement &, const SnowflakeTimeTravel &);
void validateSnowflakeSnapshotTypes(Compilation &);
void validateTimesTen(Compilation &, const ModelStatement &);
void validateVoltDb(Compilation &, QueryId root, const ScriptContext &);
void validateKsqlDb(Compilation &, QueryId root, const ScriptContext &);
void validateSqlAnywhere(Compilation &, QueryId root, const ScriptContext &);
std::string decodeSqlAnywhereQuoted(std::string_view raw, bool identifier, bool sapIq = false);
bool sqlAnywhereLimitInKeywordList(std::string_view);
void validatePinotTable(Compilation &, const ModelStatement &);
TypeResolution resolvePinotType(const BasicTypeSpec<std::vector<std::string>> &, TypeUse);
void validateCqlIndex(Compilation &, const ModelStatement &, const TableDefinition *, const CatalogSnapshot *);
void validateOscarIndexNames(Compilation &);
void validateManticore(Compilation &);
void validateTranswarpLayouts(Compilation &);
void validateTypedDialectSemantics(Compilation &);
void validateHsqlDbHistoricalBounds(Compilation &);
void validateVerticaProjectionSemantics(Compilation &);
void validateTeradataSamples(Compilation &);
void validateSqliteJsonWalks(Compilation &);
void validateSnowflakeSemiStructuredCall(Compilation &, const ModelStatement &, const ModelExpression &,
                                        std::string_view, const std::vector<SqlType> &);
std::optional<SqliteJsonWalkKind> sqliteJsonWalkKind(std::string_view);
std::string_view sqliteJsonWalkName(SqliteJsonWalkKind);
bool sqliteJsonWalkAvailable(const LanguageOptions &, SqliteJsonWalkKind);
std::optional<SqliteJsonWalkKind> sqliteJsonWalkRelation(const std::vector<std::string> &);
TableDefinition sqliteJsonWalkOutput(std::string name);
std::optional<std::string> validateOracleSessionSetting(const OracleSessionSetting &);
std::string_view postgresGenerationSystemColumn(const ModelDdl &, const ModelExpression &);
void validatePostgresGeneratedColumns(Compilation &);
void validateGeneratedColumnWrites(Compilation &, const ModelStatement &, std::optional<std::size_t> sourceWidth);
std::optional<std::string> validateOracleCompilerSetting(const OracleSessionSetting &);
void validateOracleFlashback(Compilation &);
void validateTiDbSnapshots(Compilation &);
void validateCockroachHistoricalReads(Compilation &);
std::optional<std::string> fixedCockroachTimestamp(const ModelExpression &);
std::optional<Diagnostic> validateCockroachTimestampSyntax(Compilation &, const ModelStatement &, ExprId, bool transaction);
void validateTiDbTtlAmount(Compilation &, const ModelStatement &);
bool possibleTiDbTtlColumn(ValueType, const SqlType *);
std::optional<Diagnostic> applyTiDbTtl(TableDefinition &, const BasicTiDbTtl<std::string> &);
void validateTiDbTimestamp(Compilation &, const ModelStatement &, ExprId);
std::optional<Diagnostic> observeTiDbSnapshotContext(TiDbReadContext &, const ModelProgram &, QueryId);
std::optional<bool> duckDbColumnLambdaMatches(const ModelStatement &, ExprId lambda,
                                               std::string_view name, std::size_t index, std::size_t &budget);
void validateDuckDbLambdas(Compilation &);
std::optional<SqlType> oracleVersionColumnType(std::string_view name);
const std::array<std::string_view, 6> &oracleVersionColumnNames();
void validateH2TypedTables(Compilation &);
bool possibleMySqlJsonPath(std::string_view);
inline constexpr std::string_view mySqlJsonValueTypes[] = {
    "BINARY", "CHAR", "DATE", "DATETIME", "DECIMAL", "DOUBLE", "FLOAT", "JSON",
    "NCHAR", "REAL", "SIGNED", "TIME", "UNSIGNED", "YEAR"};
bool mySqlBinaryLiteral(std::string_view);
bool mySqlBinaryLiteralHasValidUtf8(std::string_view, bool allowFourBytes);
inline constexpr std::string_view mySqlLiteralCharsets[] = {
    "armscii8", "ascii", "big5", "binary", "cp1250", "cp1251", "cp1256", "cp1257", "cp850",
    "cp852", "cp866", "cp932", "dec8", "eucjpms", "euckr", "filename", "gb18030", "gb2312", "gbk", "geostd8",
    "greek", "hebrew", "hp8", "keybcs2", "koi8r", "koi8u", "latin1", "latin2", "latin5", "latin7",
    "macce", "macroman", "sjis", "swe7", "tis620", "ucs2", "ujis", "utf16", "utf16le", "utf32",
    "utf8", "utf8mb3", "utf8mb4"};
std::string mySqlLiteralCharacterSet(std::string_view introducer);
void validatePostgresJsonSemantics(Compilation &);
bool possibleJsonLiteral(std::string_view, bool allowBom = false);
void inferSqlTypes(Compilation &, const std::vector<QueryId> &,
                   std::size_t startQuery = 0, std::size_t startBinding = 0);
void pushTypeName(BasicTypeSpec<std::vector<std::string>> &, Dialect, const std::string &, bool); void setTypeName(BasicTypeSpec<std::vector<std::string>> &, Dialect, const QualifiedName &); QualifiedName typeNameAsQualified(const BasicTypeSpec<std::vector<std::string>> &); ModelExpression makeExpr(ExprKind, SourceRange, std::string = {}, QualifiedName = {}, std::vector<ExprId> = {}); QualifiedName exprNameAsQualified(const ModelExpression &); std::vector<std::string> canonicalNames(Dialect, const std::vector<NamePart> &); void setTableName(ModelTable &, Dialect, const QualifiedName &); void setTableAlias(ModelTable &, Dialect, const NamePart &); void setDdlName(ModelDdl &, Dialect, const QualifiedName &); void setDdlIndexedTable(ModelDdl &, Dialect, const QualifiedName &);
void setDdlIndexedTable(ModelDdl &, Dialect, const QualifiedName &);
void validateGroupingSemantics(Compilation &);
bool trinoMapConstructor(const ModelExpression &);
SqlType trinoOrdinalityType();
std::vector<ColumnDefinition> trinoUnnestFields(const SqlType &);
std::optional<std::vector<ColumnDefinition>> sparkGeneratorColumns(
    const ModelStatement &, const BasicSparkGenerator<std::vector<std::string>> &,
    const std::vector<SqlType> &, SqlExtension, Compilation *diagnostics = nullptr);
std::optional<SqlType> sparkConstructedType(const ModelStatement &, const ModelExpression &,
                                           const std::vector<SqlType> &, Compilation *diagnostics = nullptr);
std::optional<TypeResolution> resolveDuckDbNumericType(const BasicTypeSpec<std::vector<std::string>> &);
SqlType inferDuckDbDivision(const ModelStatement &, const ModelExpression &, SqlType, SqlType,
                            std::optional<bool> integerDivision);
void validateCockroachIndex(Compilation &, const ModelStatement &);
void validateYugabyteTableLayout(Compilation &, const ModelStatement &);
SqlType postgresCycleMarkType(Compilation &, const ModelExpression &, const ModelExpression &);
SqlType sqlServerSerializedType(const SqlServerOutput &);
bool dmlRowVersionMayBeMissing(const ModelStatement &, DmlRowVersion);
TableDefinition inspectionOutput(const ModelInspection &, const NameResolutionContext &, const LanguageOptions &);
// Whether an unquoted catalog identifier would be parsed as syntax
// or a built-in value expression. Expects the ASCII-uppercase spelling.
bool needsIdentifierDelimiter(Dialect, const std::string &upper);
struct ParseFailure {};
struct CompilationAborted {};
void checkStop(Compilation &);
void validateDb2BusinessPeriod(Compilation &, const ModelDdl &);
void validateDb2BusinessPortion(Compilation &, const ModelStatement &, const Db2BusinessPortion &,
                               const std::vector<Assignment> &);
void validateDb2BusinessPortionTypes(Compilation &);
void validateDerbyPersistentTables(Compilation &, std::size_t first);
void validateDerbyTrigger(Compilation &, const ModelStatement &, std::size_t first);
std::optional<std::size_t> postgresParameterOrdinal(std::string_view);
enum class NameCompletionKind {
  None, Relation, RowSource, RowFunction, TableQuery, Table, View, MaterializedView, Procedure,
  Schema, Sequence, Database,
  TableColumn, TriggerFunction, FunctionObject, ProcedureObject, RoutineObject, QualifiedRelationColumn,
  SpannerStreamRelation, SpannerChangeStream,
  LockRelation, Package, IndexRelation, MySqlHandlerName, MySqlHandlerIndex,
  SqlServerAlterIndexName, SqlServerAlterIndexRelation, SqlServerStatisticsName, SqlServerDropStatisticsName,
  MySqlAlterIndexName, MySqlIndexColumn, PostgresTableIndexName, PostgresTableTriggerName,
  OracleSynonym, OracleSynonymTarget, MySqlAccount, OracleIndexName, OracleDatabaseLink, PostgresForeignWrapper, PostgresForeignServer,
  PostgresEventTrigger, PostgresEventTriggerFunction, OceanBaseTableGroup, TypeObject, VerticaProjection, AliasDeclaration,
  UpdateAssignmentTarget
};
struct CallArgumentSite {
  std::vector<std::string> routine;
  std::size_t index;
  std::unordered_set<std::string> precedingNames;
  bool procedure, associationPresent;
  std::optional<std::vector<SqlServerDynamicParameter>> sqlServerDynamicFormals = {};
  std::optional<std::string> sqlServerValueParameter = {};
};
struct PostgresTriggerWhenSite {
  std::vector<std::string> table;
  bool oldRow = false, newRow = false;
};
struct RoutineIdentityCompletionSite {
  std::vector<std::string> name;
  ObjectKind object;
  std::size_t index;
  bool outputOnly;
};
enum class SqlServerFullTextCompletion {
  None, Target, Column, PropertyColumn, Search, LanguageKeyword, LanguageValue, RankLimit, RankOrLanguage
};
inline bool possibleSqlServerFullTextColumn(ValueType type, const SqlType *descriptor = nullptr) {
  if (descriptor && descriptor->family != TypeFamily::Unknown) {
    switch (descriptor->family) {
    case TypeFamily::Character: case TypeFamily::VarCharacter: case TypeFamily::String:
    case TypeFamily::Binary: case TypeFamily::VarBinary: case TypeFamily::Bytes:
      return true;
    default:
      return false;
    }
  }
  return type == ValueType::String || type == ValueType::Binary || type == ValueType::Unknown;
}
enum class DuckDbColumnCompletion { None, Argument, NameList };
enum class TiDbExplainCompletion { None, Body, Format, Connection };
enum class TiDbAdvisorCompletion { None, Keywords, QueryText, Option, Integer, Timeout };
enum class TiDbSnapshotCompletion { None, OptionalClause, RequiredKeyword, Value };
enum class OracleFlashbackCompletion { None, OptionalClause, Clause, Scn, Time, LowerScn, LowerTime, UpperScn, UpperTime };
enum class MySqlMemberCompletion { None, Lead, Tail, Document };
enum class MySqlJsonValueCompletion { None, Path, Clauses, Type, Charset, DefaultValue, Events };
enum class MySqlFullTextCompletion { None, Column, Against, Term, Modifier };
bool possibleMySqlFullTextColumn(ValueType, const SqlType *);
enum class PostgresJsonPredicateCompletion { None, Operator, Kind, Uniqueness, UniqueKeyword, KeysKeyword };
enum class PostgresJsonCompletion { None, AfterDocument, Path, Clauses, PassingName, ResultType, Format, Wrapper, Quotes, Fallback, ResponseEvent, TablePath, TableColumn, TableColumnType };
enum class Db2OrderSite { None, Key, Of, Designator, AfterDesignator };
enum class ClickHouseTypeSlot { Regular, MapKey, NullableArgument, DictionaryValue, DictionaryKey, RowLimit };
struct NameCompletionProbe {
  std::size_t offset;
  NameCompletionKind kind = NameCompletionKind::None;
  std::optional<bool> oraclePublicSynonym = {};
  bool implicitAlias = false;
  std::optional<std::string> informixDatabase = {};
  bool informixRemoteRelation = false;
  std::optional<bool> oraclePublicDatabaseLink = {};
  std::string oracleLinkConnectionPrefix = {};
  bool oracleDatabaseLinkDdl = false, postgresForeignData = false, postgresEventTrigger = false;
  // SETTINGS and SET share a grammar. Only expose names, never values, to completion.
  std::optional<std::unordered_set<std::string>> clickHouseSettingKeys = {};
  std::optional<std::string> clickHouseSettingValue = {};
  bool clickHouseSubstitutionName = false;
  std::map<std::string, SourceRange> clickHouseSubstitutions = {};
  // Cursor slots captured before an unfinished index or view header can abort parsing.
  std::optional<InspectionKind> dorisPropertyPolicy = {};
  std::string dorisComponentType = {};
  std::optional<DorisIndexType> dorisPropertyMethod = {};
  std::vector<std::string> dorisPropertyKeys = {};
  std::string dorisPropertyValueFor = {};
  bool olapTableIndexKey = false;
  bool starRocksViewKey = false;
  std::vector<std::string> olapOutputs = {}, starRocksEarlierKeys = {};
  std::optional<ClickHouseTypeSlot> clickHouseSettingType = {};
  bool clickHouseSourceSlot = false, clickHouseFormatName = false;
  bool mySqlAccountManagement = false;
  bool mySqlReplication = false;
  bool mariaDbTriggerUpdateColumn = false;
  std::vector<std::string> columnTable = {};
  std::string columnAlias = {};
  std::optional<std::vector<std::string>> spannerStreamSelectedColumns = {};
  bool expression = false;
  std::vector<std::string> expressionKeywords = {};
  bool trimDirection = false, trimFrom = false, trimOperand = false;
  bool columnVisibility = false;
  bool mysqlUnsignedOption = false, mysqlZerofillOption = false;
  std::vector<std::string> duckDbMacroParameters = {};
  bool duckDbDropTableMacro = false;
  bool duckDbInspectionSource = false;
  bool mysqlIndexDeclaration = false;
  enum class ArrayKeySlot { None, Key, Expression };
  ArrayKeySlot mysqlArraySlot = ArrayKeySlot::None;
  bool mysqlIndexCastInput = false;
  bool mysqlIndexExpression = false;
  bool mySqlSelectIntoTarget = false;
  std::vector<std::string> mysqlInlineIndexColumns = {};
  std::optional<std::vector<std::string>> sqlServerLocalIndexColumns = {};
  std::optional<std::vector<std::string>> partitionKeyColumns = {};
  bool tiDbPartialIndexColumn = false;
  std::optional<std::vector<std::string>> ttlColumns = {};
  bool sqlServerExecValue = false, sqlServerIndexPartitionExpression = false;
  std::optional<bool> oracleOutputDestination = {}; // Whether the destination needs a collection.
  bool oracleAssignmentTarget = false;
  // Optional suffix for the private completion retry, never consumed by the SQL parser.
  std::optional<std::pair<std::size_t, std::string>> oracleMergeTail = {};
  bool mysqlPlacementAnchor = false;
  std::vector<std::string> mysqlPlacementExcluded = {};
  std::vector<std::string> dorisExcludedColumns = {};
  std::vector<std::string> oracleMergeInsertColumns = {};
  std::optional<std::vector<std::string>> oracleViewAliases = {};
  std::vector<std::string> oracleViewConstraintTarget = {};
  std::vector<std::string> oracleViewKeyColumns = {};
  bool oracleReturningColumn = false;
  bool sqlServerExecResultType = false;
  bool sqlServerSchemaBoundModule = false;
  std::optional<SqlServerMethodOwner> sqlServerStaticMethod = {};
  std::optional<SourceRange> sqlServerMethodReceiver = {};
  bool sqlServerXmlRowMethod = false, sqlServerXmlWriteMethod = false;
  bool sqlServerTriggerColumn = false;
  SqlServerFullTextCompletion sqlServerFullText = SqlServerFullTextCompletion::None;
  std::vector<std::string> sqlServerFullTextTable = {};
  std::vector<std::string> sqlServerFullTextFirstColumn = {};
  MySqlFullTextCompletion mySqlFullText = MySqlFullTextCompletion::None;
  std::vector<std::string> mySqlFullTextFirstColumn = {};
  bool sqlServerDynamicLiteral = false;
  std::optional<std::string> sqlServerDynamicDatabase = {};
  std::vector<SqlServerDynamicParameter> sqlServerDynamicParameters = {};
  std::vector<std::string> sqlServerExecKeywords = {};
  std::vector<std::string> keywords = {};
  std::vector<std::string> additiveTailKeywords = {};
  bool keywordPunctuation = false;
  Db2OrderSite db2OrderSite = Db2OrderSite::None;
  bool db2WindowOrder = false;
  bool windowModifiers = false;
  std::size_t dorisCollectionDepth = 0;
  bool preparedName = false, typeName = false, cursorName = false;
  std::vector<std::string> cockroachExcludedIndexes = {};
  bool cockroachIndexShorthand = false;
  std::optional<std::vector<std::string>> cockroachShardColumns = {};
  std::vector<std::string> postgresIndexChoices = {};
  bool collationName = false, collationSuffix = false;
  bool oraclePagination = false, oraclePaginationValue = false;
  bool postgresPaginationValue = false;
  std::optional<std::vector<std::string>> postgresPageWords = {};
  bool mysqlHandlerAliasOnly = false, mysqlHandlerExpression = false;
  std::string mysqlHandlerAlias = {};
  bool sqlServerGlobalCursor = false, sqlServerCursorUpdateColumns = false;
  bool sqlServerCursorDestination = false, sqlServerTableVariable = false;
  bool sqlServerWriteVariable = false;
  bool sqlServerOutputIntoColumn = false, sqlServerOutputIntoLocal = false;
  bool clickHouseInterpolationTarget = false;
  OracleFlashbackCompletion oracleFlashback = OracleFlashbackCompletion::None;
  TiDbExplainCompletion tiDbExplain = TiDbExplainCompletion::None;
  TiDbAdvisorCompletion tiDbAdvisor = TiDbAdvisorCompletion::None;
  TiDbSnapshotCompletion tiDbSnapshot = TiDbSnapshotCompletion::None;
  std::vector<std::string> tiDbSnapshotKeywords = {};
  bool h2TypedTableName = false, h2TypedTableValue = false;
  bool oracleSessionKeywords = false;
  bool oracleSessionSchema = false;
  bool db2SchemaValue = false, db2PathValue = false;
  bool postgresSearchPathSchema = false;
  bool postgresRoleName = false, postgresRoleDatabase = false, postgresRoleParameter = false;
  bool postgresSystemParameter = false;
  std::optional<PgReindexTarget> postgresReindexTarget = {};
  std::optional<CatalogObjectKind> postgresReplicationObject = {};
  std::optional<CatalogObjectKind> sqlServerPartitionObject = {};
  bool mySqlTablespace = false;
  std::vector<std::string> postgresTypeAttributeTarget = {};
  std::optional<std::string> postgresSubscribedPublications = {};
  bool postgresPublicationFilter = false;
  bool postgresPeriodAvailable = false, postgresPeriodColumn = false;
  bool oracleDomainIndexType = false;
  std::optional<CatalogObjectKind> privilegeCatalogObject = {};
  bool mySqlExplainDatabase = false;
  bool oracleTransactionOptions = false;
  bool cockroachTransactionOptions = false;
  bool oracleTransactionName = false;
  bool sqliteJsonRoot = false;
  bool mySqlJsonArrowPath = false;
  bool sqlServerJsonKeywords = false;
  bool sqlServerJsonReturnType = false;
  bool sqlServerJsonSearchMode = false;
  MySqlJsonArgument mySqlJsonArgument = MySqlJsonArgument::Value;
  bool sqlServerJsonPath = false;
  MySqlMemberCompletion mySqlMember = MySqlMemberCompletion::None;
  MySqlJsonValueCompletion mySqlJsonValue = MySqlJsonValueCompletion::None;
  bool jsonValueMayReturn = false, jsonValueMayEmpty = false, jsonValueMayError = false;
  PostgresJsonCompletion postgresJson = PostgresJsonCompletion::None;
  PostgresJsonPredicateCompletion postgresJsonPredicate = PostgresJsonPredicateCompletion::None;
  DuckDbColumnCompletion duckDbColumns = DuckDbColumnCompletion::None;
  std::vector<std::string> duckDbSelectedColumns = {};
  std::vector<std::string> lambdaLocals = {};
  std::vector<std::string> oracleIteratorLocals = {};
  std::shared_ptr<const TableDefinition> oracleIteratorRecord = {};
  SourceRange oracleIteratorQuerySource = {};
  std::vector<std::string> oracleIteratorRecordPath = {};
  std::shared_ptr<const std::vector<OracleIteratorCursorBinding>> oracleIteratorCursors = {};
  std::vector<std::string> oracleIteratorCursorParameters = {};
  bool oracleIteratorCursorAssociationPresent = false;
  bool oracleIteratorAllowsWeakCursor = false, oracleIteratorAllowsNamedCursor = false;
  bool duckDbColumnLambdaBody = false;
  std::optional<DuckDbLambdaFunction> duckDbLambdaArgument = {};
  std::optional<TiDbRecoveryAction> tiDbHistoricalName = {};
  bool tiDbRecoveryDestination = false;
  std::optional<std::string> oracleCursorForAttribute = {};
  std::vector<std::string> oracleBulkAttributeMembers = {};
  std::vector<std::string> ctes = {};
  // Last fully parsed sibling of the statement-level CTE containing the cursor.
  std::size_t completedCteEnd = 0;
  std::optional<CallArgumentSite> callArgument = {};
  std::optional<RoutineIdentityCompletionSite> routineIdentity = {};
  bool spannerChangeReadFunction = false;
  std::optional<PostgresTriggerWhenSite> postgresTriggerWhen = {};
  struct DerbyTriggerSite {
    std::vector<std::string> target, rows, tables;
  };
  std::optional<DerbyTriggerSite> derbyTrigger = {};
  bool exasolPreferenceExpression = false;
};
std::unique_ptr<Compilation> compileWithNameCompletion(
    Dialect, std::string, LanguageOptions, const CatalogSnapshot *,
    NameResolutionContext, NameCompletionProbe &);
std::unique_ptr<Compilation> compileWithCstEvents(Dialect, std::string, LanguageOptions, const CatalogSnapshot *, NameResolutionContext, cst::ParserCstEventRecorder *);
std::unique_ptr<Compilation> parseSyntaxWithCstEvents(Dialect, std::string, LanguageOptions, cst::ParserCstEventRecorder *);
NameCompletionKind ddlNameCompletionKind(ObjectKind);
bool sqlServerImplicitStatementStart(const Token &);
bool sqlServerTriggerRowsetName(std::string_view);
inline bool sqlServerTriggerRowsetName(const std::vector<std::string> &name) {
  // Qualification disambiguates an ordinary catalog table such as dbo.inserted.
  return name.size() == 1 && sqlServerTriggerRowsetName(name.front());
}
std::shared_ptr<const TableDefinition> sqlServerLocalTable(const NameResolutionContext &, std::string_view);
const NameResolutionContext::LocalTable *sqlServerLocalTableBinding(const NameResolutionContext &, std::string_view);
bool sqlServerSameTableType(const CatalogSnapshot *, const TableDefinition &, const TableDefinition &);
TableDefinition sqlServerTableShape(const ModelStatement &);
void validateSqlServerLocalIndexes(Compilation &, const ModelStatement &);
std::optional<Diagnostic> sqlServerMemoryTypeVersionError(const ModelDdl &, const LanguageOptions &);
std::optional<Diagnostic> declareSqlServerLocalTable(NameResolutionContext &, NameResolutionContext::LocalTable);
std::optional<Diagnostic> declareSqlServerLocalTable(NameResolutionContext &, const ModelStatement &);
} // namespace quesail::sql::compiler
