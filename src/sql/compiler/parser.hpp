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
  std::optional<std::string> informixDatabase;
  bool informixRemoteRelation = false;
  std::optional<bool> oraclePublicDatabaseLink = {};
  std::string oracleLinkConnectionPrefix = {};
  bool oracleDatabaseLinkDdl = false, postgresForeignData = false, postgresEventTrigger = false;
  // SETTINGS and SET share a grammar. Only expose names, never values, to completion.
  std::optional<std::unordered_set<std::string>> clickHouseSettingKeys = {};
  std::optional<std::string> clickHouseSettingValue = {};
  bool clickHouseSubstitutionName = false;
  std::map<std::string, SourceRange> clickHouseSubstitutions;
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
  std::vector<std::string> sqlServerFullTextTable;
  std::vector<std::string> sqlServerFullTextFirstColumn = {};
  MySqlFullTextCompletion mySqlFullText = MySqlFullTextCompletion::None;
  std::vector<std::string> mySqlFullTextFirstColumn;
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
  std::vector<std::string> postgresIndexChoices;
  bool collationName = false, collationSuffix = false;
  bool oraclePagination = false, oraclePaginationValue = false;
  bool postgresPaginationValue = false;
  std::optional<std::vector<std::string>> postgresPageWords;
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
  std::vector<std::string> oracleIteratorLocals;
  std::shared_ptr<const TableDefinition> oracleIteratorRecord = {};
  SourceRange oracleIteratorQuerySource;
  std::vector<std::string> oracleIteratorRecordPath = {};
  std::shared_ptr<const std::vector<OracleIteratorCursorBinding>> oracleIteratorCursors = {};
  std::vector<std::string> oracleIteratorCursorParameters = {};
  bool oracleIteratorCursorAssociationPresent = false;
  bool oracleIteratorAllowsWeakCursor = false, oracleIteratorAllowsNamedCursor = false;
  bool duckDbColumnLambdaBody = false;
  std::optional<DuckDbLambdaFunction> duckDbLambdaArgument;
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
  std::optional<DerbyTriggerSite> derbyTrigger;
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
#include "parser_hooks.hpp"
namespace quesail::sql::compiler {
class Parser {
  friend struct OracleCorpusExtensions; friend struct SqlServerCorpusExtensions; friend struct MySqlCorpusExtensions;
public:
  explicit Parser(Compilation &context);
  virtual ~Parser() = default;
  void parse();
  void setNameCompletionProbe(NameCompletionProbe *probe) { nameCompletionProbe_ = probe; }
  void setCstEventRecorder(cst::ParserCstEventRecorder *recorder) { cstRecorder_ = recorder; }
  const std::vector<Diagnostic> &analysisDiagnostics() const { return analysisDiagnostics_; }
  BasicTypeSpec<std::vector<std::string>> parseTypeAt(std::size_t byteOffset);
  std::pair<ModelTrigger, std::size_t> parseMySqlTriggerHeaderAt(std::size_t byteOffset); std::string canon(const NamePart &p) const { return canonicalIdentifier(context_.dialect, p.text, p.quoted); } std::vector<std::string> canon(const QualifiedName &q) const { return canonicalNames(context_.dialect, q); }
  std::vector<SqlServerDynamicParameter> sqlServerDynamicParameterDeclarations();
  const ParsedProgram &parsed() const { return parsed_; } ParsedProgram takeParsed() { return std::move(parsed_); }
  const ModelExpression &astExpr(ExprId id) const { return parsed_.expression(id); } ModelExpression &astExprMut(ExprId id) { return parsed_.mutableExpression(id); } ExprId astAddExpr(ModelExpression node) { return parsed_.addExpr(std::move(node)); }
  const ModelStatement &astQuery(QueryId id) const { return parsed_.query(id); } ModelStatement &astQueryMut(QueryId id) { return parsed_.mutableQuery(id); } QueryId astAddQuery(ModelStatement query) { return parsed_.addQuery(std::move(query)); }
  std::size_t astExprCount() const { return parsed_.exprCount(); } std::size_t astQueryCount() const { return parsed_.queryCount(); }
  // Procedural dollar-quoted bodies supply a separately lexed stream whose
  // ranges still refer to this compilation source. Only used for type parsing.
  void setTypeTokenStream(const std::vector<Token> &);
protected:
  Compilation &context_; ParsedProgram parsed_;
  DialectCapabilities caps_;
  ParserHooks hooks_;
  std::vector<Token> tokens_;
  std::size_t cursor_ = 0, depth_ = 0, syntaxNodes_ = 0, caseDepth_ = 0; friend class ParserCheckpoint; ParserCheckpoint makeCheckpoint() noexcept; void advanceCursorTo(std::size_t nextCursor) noexcept;
  void checkCaseDepth() const;
  std::vector<std::size_t> mysqlClosingParens_;
  mutable LookaheadMemoCache lookaheadMemo_;
  bool mergeOutput_ = false;
  bool postgresReturning_ = false;
  bool oracleReturning_ = false;
  bool postgresTriggerPredicate_ = false;
  bool gbaseFragmentPredicate_ = false;
  bool oraclePaginationExpression_ = false;
  bool mysqlIndexDefiningTable_ = false;
  struct MySqlIndexCastSite {
    std::size_t begin;
    IndexElement &key;
    bool alreadyMultiValued;
  };
  MySqlIndexCastSite *mysqlIndexCast_ = nullptr;
  void mysqlArraySuffix(std::size_t begin, const BasicTypeSpec<std::vector<std::string>> &type,
                        std::string_view charset = {}, bool explicitInteger = false);
  const ModelDdl *mysqlExpressionIndex_ = nullptr;
  const ModelDdl *tiDbPartialIndex_ = nullptr;
  OracleFlashbackCompletion oracleFlashbackExpression_ = OracleFlashbackCompletion::None;
  std::vector<Diagnostic> analysisDiagnostics_;
  bool recoveryEnabled_ = false;
  bool statementRecovered_ = false;
  cst::ParserCstEventRecorder *cstRecorder_ = nullptr;
  struct CstSpanGuard {
    const Parser &parser;
    std::size_t handle = std::size_t(-1);
    int initialUncaught = 0;
    CstSpanGuard(const Parser &p, cst::SyntaxKind kind, std::size_t beginByte)
        : parser(p), initialUncaught(std::uncaught_exceptions()) {
      if (parser.cstRecorder_) handle = parser.cstRecorder_->openSpan(kind, beginByte);
    }
    ~CstSpanGuard() {
      if (!parser.cstRecorder_ || handle == std::size_t(-1)) return;
      if (std::uncaught_exceptions() == initialUncaught && parser.cursor_ > 0) {
        parser.cstRecorder_->finishSpan(handle, parser.previous().range.end);
      } else {
        parser.cstRecorder_->abandonSpan(handle);
      }
    }
  };
  bool recoveryBudgetRemaining() const;
  ExprId makeErrorExpr(SourceRange range);
  void reportDiagnostic(DiagnosticCode code, SourceRange range, std::string message,
                        std::string expected = {}) const;
  bool expectRecoverable(std::string_view spelling);
  bool atJoinBoundary() const;
  bool atSelectClauseBoundary() const;
  void syncToClauseBoundary(bool stopAtComma, bool stopAtCloseParen);
  void syncToJoinOrClauseBoundary(bool stopAtComma);
  void syncInsideParens(bool stopAtComma);
  void syncDmlAssignmentBoundary();
  std::optional<ExprId> recoverMissingExpression(std::size_t begin, bool stopAtComma, bool stopAtCloseParen);
  ExprId parseRecoverableBinaryRhs(std::size_t begin, int operandMinimum, bool postgresqlRestricted);
  ExprId parseRecoverableCaseBranchExpr(std::size_t begin);
  bool recordingExpected_ = false;
  std::size_t expectedTokenIndex_ = 0;
  mutable std::unordered_set<std::string> seenExpectedKeywords_;
  mutable std::unordered_set<std::string> seenExpectedSymbols_;
  void recordExpectedSpelling(std::string_view spelling) const;
  void recordExpectedIdentifier() const;
  void recordExpectedExpression() const;
  void recordExpectedTypeName() const;
  std::size_t projectionExpressionDepth_ = 0;
  std::size_t postgresSubstringInputDepth_ = 0;
  bool clickHouseLambdaAhead() const;
  ExprId lambdaExpression();
  const Token &current() const;
  void seek(std::size_t byteOffset);
  ModelTrigger mySqlTriggerHeader(bool drop);
  std::uint64_t mySqlStorageParameter(bool size);
  std::optional<ModelStatement> spannerChangeStreamStatement();
  bool spannerChangeReadAhead() const;
  ModelTable spannerChangeReadSource();
  const Token &previous() const;
  bool at(std::string_view spelling, std::size_t ahead = 0) const;
  std::size_t keywordPhraseLength(std::string_view words) const;
  std::optional<std::size_t> privilegeOnOffset(std::string_view recipient, bool allowOnCommit = false) const;
  bool eat(std::string_view spelling);
  Token take();
  void expect(std::string_view spelling);
  [[noreturn]] void fail(std::string message,
                         DiagnosticCode code = DiagnosticCode::ExpectedToken,
                         std::string expected = {}) const;
  bool unreservedNameAhead(std::size_t ahead) const;
  virtual bool nameToken() const;
  bool functionNameToken() const { return hooks_.expr.functionNameToken ? hooks_.expr.functionNameToken(*this) : nameToken(); }
  bool defaultFunctionNameToken() const { return nameToken(); }
  bool typeNameToken() const {
    if (recordingExpected_ && cursor_ == expectedTokenIndex_) recordExpectedTypeName();
    return hooks_.expr.typeNameToken ? hooks_.expr.typeNameToken(*this) : nameToken();
  }
  bool defaultTypeNameToken() const { return nameToken(); }
  bool contextualIdentifier(std::string_view word) const { return hooks_.expr.contextualIdentifier ? hooks_.expr.contextualIdentifier(*this, word) : false; }
  bool bareProjectionAliasToken() const { return hooks_.expr.bareProjectionAliasToken ? hooks_.expr.bareProjectionAliasToken(*this) : nameToken(); }
  bool trailingProjectionAlias() const;
  NamePart namePart(bool qualified = false);
  NamePart declaredAlias();
  QualifiedName qualifiedName(bool allowStar = false,
                              NameCompletionKind kind = NameCompletionKind::None,
                              bool columnExpression = false);
  QualifiedName referencedName(NameCompletionKind kind) { return qualifiedName(false, kind); }
  struct CompletionCteScope {
    std::vector<std::string> &names;
    const std::size_t size;
    const bool shared;
    explicit CompletionCteScope(std::vector<std::string> &names, bool shared = false)
        : names(names), size(names.size()), shared(shared) {}
    ~CompletionCteScope() { if (!shared) names.resize(size); }
  };
  std::vector<std::string> completionCtes_;
  bool completionNameAhead() const;
  bool mysqlColumnReplacementGuard();
  void mysqlColumnPlacement(const QualifiedName &, BasicAlterAction<std::string, std::vector<std::string>> &);
  void mysqlIndexDirectives(ModelDdl &);
  bool mysqlAlterDirective(ModelDdl &);
  void noteReferencedName(NameCompletionKind);
  void noteTableColumn(const QualifiedName &table, const std::optional<NamePart> &alias = {});
  void noteTableColumn(const ModelTable &); void noteTableColumn(const std::vector<std::string> &name) { ModelTable t; t.name = name; noteTableColumn(t); }
  NameCompletionProbe *nameCompletionProbe_ = nullptr;
  ExprId node(ModelExpression expression); ExprId node(ExprKind k, SourceRange r, std::string v = {}, QualifiedName n = {}, std::vector<ExprId> ops = {}) { return node(makeExpr(k, r, std::move(v), std::move(n), std::move(ops))); }
  void syntaxNode();
  void requireScalar(ExprId expression);
  void groupingClause(ModelStatement &);
  std::size_t groupingSetCount_=0,groupingReferenceCount_=0;
  // Some enclosing productions own COLLATE at the outer expression boundary
  // (such as a conflict index key and a column definition with DEFAULT).
  ExprId expression(int minimumPrecedence = 0, bool postgresqlRestricted = false,
                    bool enclosingCollation = false);
  std::optional<std::size_t> qualifyComparison_;
  ExprId starRocksQualify(const ModelStatement &);
  QualifiedName collationName();
  ExprId postgresIndexExpression();
  ConflictTarget<QualifiedName>::Option postgresIndexOption(bool storage);
  std::vector<ConflictTarget<QualifiedName>::Option> postgresIndexOptions(
      bool storage, std::string_view vectorMethod = {});
  int collationPrecedence() const;
  std::optional<ExprId> timeZoneSuffix(ExprId, std::size_t begin, int minimum);
  ExprId mySqlUtcCast(ExprId, std::size_t begin);
  int mysqlExpressionLevel(ExprId) const;
  int postgresqlNonAssociativeLevel(ExprId) const;
  ExprId primary();
  ExprId mySqlLiteral(std::string introducer = {});
  ExprId sqlServerJsonScalarCall(QualifiedName, std::size_t begin, const SqlServerJsonScalar &);
  ExprId sqlServerJsonConstructor(QualifiedName, std::size_t begin, SqlServerJsonSyntax);
  ExprId sqlServerFullTextPredicate(QualifiedName, std::size_t begin);
  ExprId sqlServerStringAgg(QualifiedName, std::size_t begin);
  std::optional<ExprId> db2OrderOf(bool inWindow);
  std::optional<ExprId> readDb2Register();
  std::optional<Db2BusinessPortion> db2WritePortion();
  ExprId sqlServerFullTextSearchTerm();
  ExprId sqlServerFullTextLanguageTerm();
  void sqlServerFullTextTableArguments(SqlServerTableFunctionSyntax &);
  ExprId mySqlJsonCall(QualifiedName, std::size_t begin, const MySqlJsonFunction &);
  ExprId mySqlJsonValue(QualifiedName, std::size_t begin);
  ExprId sqlTrim(std::size_t begin); ExprId postgresKeywordFunction(QualifiedName name, std::size_t begin, std::string_view word);
  ExprId mySqlFullTextSearch();
  ExprId postgresJsonFunction(QualifiedName, std::size_t begin);
  void notePostgresJson(PostgresJsonCompletion, std::initializer_list<const char *> = {});
  PostgresJsonFormat postgresJsonFormat();
  ExprId postgresJsonPredicate(ExprId, std::size_t, bool);
  PostgresJsonWrapper postgresJsonWrapper();
  PostgresJsonQuotes postgresJsonQuotes();
  bool postgresJsonBehaviorAhead() const;
  PostgresJsonBehavior postgresJsonBehavior();
  ModelTable postgresJsonTableSource();
  std::vector<BasicPostgresJsonTableColumn<NamePart, QualifiedName>> postgresJsonTableColumns(std::size_t &);
  ExprId sqlServerConversion(std::string function, std::size_t begin);
  ExprId patternEscapeOperand(int minimum);
  ExprId functionArgument(const QualifiedName &,std::size_t index);
  ExprId callArgument(const QualifiedName &, std::size_t,
                      std::unordered_set<std::string> &named, bool procedure, bool remote = false);
  const RoutineDefinition *oracleAssociativeType(const QualifiedName &) const;
  ExprId oracleAssociativeExpression(QualifiedName, std::size_t, const RoutineDefinition &);
  ExprId oracleAssociativeIterator(const RoutineDefinition &, bool indexedChoices);
  void noteOracleIteratorLocals();
  std::uint32_t oracleIteratorReference(const QualifiedName &) const;
  struct OracleIteratorScope {
    const OracleAssociativeIteration::Iterand *binding;
    std::shared_ptr<const TableDefinition> record;
    SourceRange query;
  };
  std::vector<OracleIteratorScope> oracleIteratorScopes_;
  std::uint32_t nextOracleIteratorSymbol_ = 0;
  bool typedLiteralAhead() const;
  ExprId typedLiteral();
  Token googleSqlLiteralChunks(bool typed = false);
  ExprId googleSqlArrayConstructor();
  ExprId googleSqlUnnestArgument();
  ExprId warehouseStructConstructor();
  bool intervalAhead() const;
  ExprId intervalExpression();
  IntervalSpec trinoIntervalQualifier();
  IntervalUnit mySqlIntervalUnit();
  ExprId extractExpression();
  void intervalTypeTail(BasicTypeSpec<std::vector<std::string>> &);
  bool oracleWindowValueArgument_ = false;
  bool windowProbeHere(std::size_t ahead = 0) const;
  void noteWindowModifiers(std::initializer_list<const char *>);
  bool windowNullTreatmentAhead() const;
  WindowNullTreatmentSyntax readWindowNullTreatment();
  std::pair<std::optional<WindowNullTreatmentSyntax>, std::optional<WindowValuePositionSyntax>>
  windowCallModifiers(ExprId base);
  ExprId window(ExprId);
  ExprId oracleListAgg(QualifiedName, std::size_t begin);
  ExprId mysqlOrderedAggregate(QualifiedName, std::size_t begin, bool jsonArray);
  struct PendingWindow {
    WindowSpec spec;
    std::vector<ExprId> keys;
    std::optional<NamePart> parent;
    std::optional<WindowSource> source = {}; bool pureAlias = false;
  };
  struct WindowReference {
    ExprId expression;
    PendingWindow window;
    bool copy;
  };
  struct WindowScope {
    std::map<std::string, PendingWindow> definitions;
    std::vector<NamePart> names;
    std::vector<WindowReference> references;
  };
  std::vector<std::unique_ptr<WindowScope>> windowScopes_;
  std::size_t expandedWindowOperands_ = 0;
  PendingWindow windowBody();
  bool namedWindowsAllowed() const;
  void requireNamedWindows() const;
  std::string windowName(const NamePart &) const;
  bool deferWindowError(DiagnosticCode,SourceRange,std::string);
  PendingWindow inheritWindow(PendingWindow, const PendingWindow &);
  void windowClause(ModelStatement &);
  void resolveWindows(ModelStatement &);
  ExprId mySqlCharsetConversion(ExprId base, std::size_t begin, BasicTypeSpec<std::vector<std::string>> type);
  ExprId castType(ExprId base, std::size_t begin,
                  bool closeParenthesis = false);
  QueryId nestedQuery();
  ExprId caseExpression(std::size_t begin);
  struct DmlGrammar {
    bool mysql = false, updateFrom = false, deleteUsing = false;
    bool conflict = false, returning = false, returningInto = false;
    bool output = false, defaultValues = true, multiValues = true;
    bool leadingWith = true, qualifiedAssignment = false;
    bool naturalUsing = true, defaultExpression = true;
    bool insertTargetAlias = false, openGaussDuplicateKey = false;
    bool cockroachUpsert = false, returningNothing = false;
    bool deleteFromOptional = false, deleteSecondFrom = false;
  };
  virtual DmlGrammar dmlGrammar() const = 0;
  struct DdlGrammar {
    bool mysql = false, oracle = false, postgres = false, sqlserver = false,
         sqlite = false, tidb = false, oceanbase = false, h2 = false;
  };
  virtual DdlGrammar ddlGrammar() const = 0;
  virtual void validateDialectStatement(const ModelStatement &) {}
  void finishDialectStatement(ModelStatement & s) { if (hooks_.stmt.finishDialectStatement) hooks_.stmt.finishDialectStatement(*this, s); }
  void beforeStatementParsed() { if (hooks_.stmt.beforeStatementParsed) hooks_.stmt.beforeStatementParsed(*this); }
  void afterStatementParsed(const ModelStatement & s) { if (hooks_.stmt.afterStatementParsed) hooks_.stmt.afterStatementParsed(*this, s); }
  ModelStatement inspectionStatement() { return hooks_.stmt.inspectionStatement ? hooks_.stmt.inspectionStatement(*this) : defaultInspectionStatement(); }
  ModelStatement defaultInspectionStatement();
  ModelStatement tableLockStatement();
  ModelStatement mysqlSessionLocks();
  ModelStatement mysqlHandler();
  ModelStatement rowPolicyStatement();
  ModelStatement h2Explain();
  bool mysqlExplainAhead() const;
  bool mysqlSetVariablesAhead() const;
  ModelStatement mysqlSetVariables();
  ModelStatement mysqlLoadStatement();
  MySqlFileFormat mysqlFileFormat();
  bool mysqlFileOutputAhead() const;
  void mysqlSelectFileOutput(ModelStatement &, MySqlFileOutputPlacement);
  bool mySqlSelectIntoAhead() const;
  MySqlIntoPlacement mySqlSelectDestination(ModelStatement &, MySqlIntoPlacement);
  ModelStatement mysqlSignalStatement();
  ModelStatement mysqlExplain();
  bool oceanBaseExplainAhead() const;
  ModelStatement oceanBaseExplain();
  ModelStatement tiDbExplain();
  bool tiDbExplainAhead() const;
  ModelStatement tiDbIndexAdvisor();
  std::optional<H2RowFunctionKind> h2RowFunctionAhead() const;
  ModelTable h2RowFunctionSource(JoinKind, H2RowFunctionKind);
  ModelStatement h2CallTable();
  ModelStatement postgresExplain();
  bool dialectExplainAhead() const { return hooks_.stmt.dialectExplainAhead && hooks_.stmt.dialectExplainAhead(*this); }
  ModelStatement dialectExplain() { return hooks_.stmt.dialectExplain ? hooks_.stmt.dialectExplain(*this) : defaultDialectExplain(); }
  ModelStatement defaultDialectExplain();
  ModelStatement tiDbRecovery();
  ModelStatement postgresPrepared();
  bool dialectPreparedAhead() const { return hooks_.stmt.dialectPreparedAhead && hooks_.stmt.dialectPreparedAhead(*this); }
  ModelStatement dialectPrepared() { return hooks_.stmt.dialectPrepared ? hooks_.stmt.dialectPrepared(*this) : defaultDialectPrepared(); }
  ModelStatement defaultDialectPrepared();
  ModelStatement postgresCursor();
  bool sqlServerCursorAhead() const;
  ModelStatement sqlServerCursor();
  bool sqlServerLocalVariableAhead(std::size_t offset = 0) const;
  bool sqlServerScalarStatementAhead() const;
  bool postgresRoleAhead() const;
  ModelStatement postgresRoleStatement();
  bool oracleSynonymAhead() const;
  bool oracleDatabaseLinkAhead() const;
  bool postgresForeignDataAhead() const;
  bool postgresEventTriggerAhead() const;
  bool oracleStorageAhead() const;
  ModelStatement oracleStorageStatement();
  OracleStorageSize oracleStorageSize(bool allowZero = false);
  OracleFileAutoextend oracleFileAutoextend();
  std::vector<OracleStorageFile> oracleStorageFiles();
  OracleFileReference oracleStorageFileReference();
  void oracleCreateStorage(ModelOracleStorage &);
  void oracleAlterStorage(ModelOracleStorage &);
  ModelStatement oracleSynonymStatement();
  ModelStatement oracleDatabaseLinkStatement();
  ModelStatement postgresForeignDataStatement();
  ModelStatement postgresEventTriggerStatement();
  void postgresCreateForeignTable(ModelDdl &);
  std::vector<PgForeignOption> postgresForeignOptions(bool edit);
  std::string oracleDatabaseLinkName(const OracleDatabaseLinkOptions *ddl = nullptr);
  QualifiedName oracleQualifiedLinkSuffix();
  std::shared_ptr<const OracleDatabaseLinkReference> damengModuleLink();
  OracleDatabaseLinkReference oracleLinkSuffix();
  std::shared_ptr<const OracleDatabaseLinkReference> oracleRemoteInvocation(
      const QualifiedName &, std::vector<ExprId> &, bool procedure);
  void oracleDatabaseLinkReference(ModelTable &);
  ModelOracleDatabaseLink::Identity oracleLinkIdentity(bool credential);
  bool mySqlAccountAhead() const;
  ModelStatement mySqlAccountStatement();
  bool mySqlReplicationAhead() const;
  ModelStatement mySqlReplicationStatement();
  std::optional<SqlServerScalarOperator> sqlServerScalarOperatorAhead(std::size_t offset) const;
  SqlServerScalarName sqlServerScalarName();
  std::shared_ptr<const ModelSqlServerScalarAssignment> sqlServerScalarAssignment();
  bool sqlServerXmlModifyAhead() const;
  ExprId sqlServerXmlModifyArgument(std::optional<SourceRange> receiver = {});
  ModelStatement sqlServerScalarStatement();
  bool sqlServerTableDeclarationAhead() const;
  bool sqlServerTableVariableName(ModelTable &, NameCompletionKind);
  ModelStatement sqlServerTableDeclaration();
  void sqlServerTableDefinition(ModelDdl &, bool userDefinedType);
  BasicSqlServerLocalIndex<std::string> sqlServerLocalIndex(const ModelDdl &, std::optional<std::size_t> column = {});
  SqlServerHashBuckets sqlServerHashBuckets();
  bool sqlServerLocalTableDefinition_ = false;
  void oracleErrorLogging(ModelStatement &);
  ModelStatement oracleMultiInsert();
  ModelStatement pragmaStatement() { return hooks_.stmt.pragmaStatement ? hooks_.stmt.pragmaStatement(*this) : defaultPragmaStatement(); }
  ModelStatement defaultPragmaStatement();
  ModelStatement sqliteMaintenanceStatement();
  ModelStatement vacuumStatement() { return hooks_.stmt.vacuumStatement ? hooks_.stmt.vacuumStatement(*this) : defaultVacuumStatement(); }
  ModelStatement defaultVacuumStatement();
  ModelStatement postgresMaintenanceStatement() { return hooks_.stmt.postgresMaintenanceStatement ? hooks_.stmt.postgresMaintenanceStatement(*this) : defaultPostgresMaintenanceStatement(); }
  ModelStatement defaultPostgresMaintenanceStatement();
  ModelStatement postgresPublicationStatement() { return hooks_.stmt.postgresPublicationStatement ? hooks_.stmt.postgresPublicationStatement(*this) : defaultPostgresPublicationStatement(); }
  ModelStatement defaultPostgresPublicationStatement();
  ModelStatement postgresSubscriptionStatement() { return hooks_.stmt.postgresSubscriptionStatement ? hooks_.stmt.postgresSubscriptionStatement(*this) : defaultPostgresSubscriptionStatement(); }
  ModelStatement defaultPostgresSubscriptionStatement();
  const QualifiedName *postgresPublicationFilterTable_ = nullptr;
  ModelStatement copyStatement() { return hooks_.stmt.copyStatement ? hooks_.stmt.copyStatement(*this) : defaultCopyStatement(); }
  ModelStatement defaultCopyStatement();
  void createVirtualTable(ModelDdl & ddl) { return hooks_.ddl.createVirtualTable ? hooks_.ddl.createVirtualTable(*this, ddl) : defaultCreateVirtualTable(ddl); }
  void defaultCreateVirtualTable(ModelDdl & ddl);
  TriggerDefiner storedObjectDefiner();
  RoleAccount mySqlRoleAccount(bool allowCurrentUser = false);
  ModelStatement triggerStatement() { return hooks_.stmt.triggerStatement ? hooks_.stmt.triggerStatement(*this) : defaultTriggerStatement(); }
  ModelStatement defaultTriggerStatement();
  ModelStatement packageStatement() { return hooks_.stmt.packageStatement ? hooks_.stmt.packageStatement(*this) : defaultPackageStatement(); }
  ModelStatement defaultPackageStatement();
  ModelStatement compatiblePackageStatement();
  BasicTypeSpec<std::vector<std::string>> typeSpec(bool literalName=false);
  void typePrefix(BasicTypeSpec<std::vector<std::string>> & t) { if (hooks_.type.typePrefix) hooks_.type.typePrefix(*this, t); }
  virtual bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) { return false; }
  bool warehouseAngleTypeArguments(BasicTypeSpec<std::vector<std::string>> &);
  bool wrappedArrayType(BasicTypeSpec<std::vector<std::string>> &);
  bool allowsNumericTypeModifier(const BasicTypeSpec<std::vector<std::string>> & t, std::string_view m) const { return hooks_.type.allowsNumericTypeModifier ? hooks_.type.allowsNumericTypeModifier(*this, t, m) : false; }
  virtual void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) {}
  void tableOptions(ModelDdl &);
  bool mysqlEngineOrCommentOption(ModelDdl &);
  bool mysqlStorageOption(ModelDdl &);
  BasicSpannerInterleave<std::vector<std::string>> spannerInterleaveClause();
  void noteSpannerTtlColumns(const ModelDdl &);
  void spannerKeyword(std::string_view keyword, std::size_t ahead = 0);
  void createDdl(ModelStatement &, ModelDdl &);
  virtual void tableStorePrefix(ModelDdl &) {}
  bool allowsGlobalTemporaryTables() const { return caps_.allowsGlobalTemporaryTables; }
  bool allowsCreateOrReplace(ObjectKind kind) const { return hooks_.ddl.allowsCreateOrReplace ? hooks_.ddl.allowsCreateOrReplace(*this, kind) : false; }
  BasicTableIndex<std::string> tableIndex(const ModelDdl &owner,
                                      bool *ifNotExists = nullptr);
  virtual bool customTableElement(ModelDdl &) { return false; }
  bool customInlineIndexAhead(std::size_t offset = 0) const { return hooks_.ddl.customInlineIndexAhead ? hooks_.ddl.customInlineIndexAhead(*this, offset) : false; }
  BasicTableIndex<std::string> customInlineIndex(const ModelDdl & ddl) { return hooks_.ddl.customInlineIndex ? hooks_.ddl.customInlineIndex(*this, ddl) : BasicTableIndex<std::string>{}; }
  void customIndexTail(ModelDdl & ddl) { if (hooks_.ddl.customIndexTail) hooks_.ddl.customIndexTail(*this, ddl); }
  BasicTablePartition<std::string> mysqlPartitionSpec(bool temporary);
  BasicConstraint<std::string, std::vector<std::string>>
  constraintSpec(std::optional<NamePart> column = {});
  bool constraintStart() const;
  bool customConstraintColumns(BasicConstraint<std::string, std::vector<std::string>> & c) { return hooks_.ddl.customConstraintColumns ? hooks_.ddl.customConstraintColumns(*this, c) : false; }
  void customConstraintTail(BasicConstraint<std::string, std::vector<std::string>> & c) { if (hooks_.ddl.customConstraintTail) hooks_.ddl.customConstraintTail(*this, c); }
  bool takeGlobalIndexPrefix(ModelDdl & ddl) { return hooks_.ddl.takeGlobalIndexPrefix ? hooks_.ddl.takeGlobalIndexPrefix(*this, ddl) : false; }
  virtual bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) { return false; }
  void columnTypeOptions(BasicColumnSpec<std::string, std::vector<std::string>> & c) { if (hooks_.ddl.columnTypeOptions) hooks_.ddl.columnTypeOptions(*this, c); }
  bool customColumnGeneration(BasicColumnSpec<std::string, std::vector<std::string>> & c) { return hooks_.ddl.customColumnGeneration ? hooks_.ddl.customColumnGeneration(*this, c) : false; }
  bool customColumnType(BasicColumnSpec<std::string, std::vector<std::string>> & c) { return hooks_.ddl.customColumnType ? hooks_.ddl.customColumnType(*this, c) : false; }
  bool customGeneratedAs(BasicColumnSpec<std::string, std::vector<std::string>> & c, IdentityKind k) { return hooks_.ddl.customGeneratedAs ? hooks_.ddl.customGeneratedAs(*this, c, k) : false; }
  bool supportsGeneratedIdentity() const { return caps_.supportsGeneratedIdentity || ddlGrammar().postgres || ddlGrammar().oracle || ddlGrammar().h2; }
  bool customIdentityOptions(BasicColumnSpec<std::string, std::vector<std::string>> & c) { return hooks_.ddl.customIdentityOptions ? hooks_.ddl.customIdentityOptions(*this, c) : false; }
  virtual bool customTableOption(ModelDdl &) { return false; }
  void createTableQueryTail(ModelDdl & ddl) { return hooks_.ddl.createTableQueryTail ? hooks_.ddl.createTableQueryTail(*this, ddl) : defaultCreateTableQueryTail(ddl); }
  void defaultCreateTableQueryTail(ModelDdl & ddl);
  void materializedViewQueryTail(ModelDdl & ddl) { return hooks_.ddl.materializedViewQueryTail ? hooks_.ddl.materializedViewQueryTail(*this, ddl) : defaultMaterializedViewQueryTail(ddl); }
  void defaultMaterializedViewQueryTail(ModelDdl & ddl);
  std::optional<NativeUpsertMode> nativeUpsertMode() const { return hooks_.stmt.nativeUpsertMode ? hooks_.stmt.nativeUpsertMode(*this) : std::nullopt; }
  void nativeUpsertTail(ModelStatement & s) { if (hooks_.stmt.nativeUpsertTail) hooks_.stmt.nativeUpsertTail(*this, s); }
  void assignments(std::vector<Assignment> &out, bool qualified, const ModelTable *target = nullptr,
                   bool updateSet = false);
  BasicColumnSpec<std::string, std::vector<std::string>>
  columnSpec(bool allowMissingType = false, bool postgresForeign = false);
  void dorisColumnRole(BasicColumnSpec<std::string, std::vector<std::string>> &);
  void dorisColumnChange(const QualifiedName &, BasicAlterAction<std::string, std::vector<std::string>> &,
                         std::optional<SourceRange> group = {});
  void layoutKeyColumns(const ModelDdl &ddl, std::vector<std::string> &columns) { if (hooks_.ddl.layoutKeyColumns) { hooks_.ddl.layoutKeyColumns(*this, ddl, columns); return; } std::vector<NamePart> raw; columnList(raw); columns = canon(raw); }
  bool vendorTableOption(ModelDdl &);
  void olapProperties(std::vector<std::pair<std::string, std::string>> &,
                      std::vector<SourceRange> *ranges = nullptr,
                      std::optional<DorisIndexType> method = {},
                      std::optional<InspectionKind> policy = {});
  std::optional<BasicRoutineIdentity<NamePart, QualifiedName>> routineIdentity(const QualifiedName &, ObjectKind);
  void validateColumnType(const BasicTypeSpec<std::vector<std::string>> & type) { if (hooks_.ddl.validateColumnType) hooks_.ddl.validateColumnType(*this, type); }
  ModelStatement statement(bool nested = false);
  virtual std::optional<ModelStatement> dialectStatement() { return std::nullopt; }
  friend struct DialectAstParser;
  void ifNotExists(ModelDdl &); void ifExists(ModelDdl &);
  std::uint64_t ddlUnsignedInteger(); ExprId sequenceIntegerLiteral(bool allowSign);
  bool damengAutoIncrementOption(ModelDdl &); ExprId quantifiedLikePatterns(std::size_t begin, ExprId left, const std::string &op, bool negated);
  virtual ExprId specializedValue() { return 0; }
  virtual ExprId postfix(ExprId base);
  ExprId dialectPredicate(ExprId lhs, int minPrec) { return hooks_.expr.dialectPredicate ? hooks_.expr.dialectPredicate(*this, lhs, minPrec) : 0; }
  void dmlTop(ModelStatement & s) { return hooks_.stmt.dmlTop ? hooks_.stmt.dmlTop(*this, s) : defaultDmlTop(s); }
  void defaultDmlTop(ModelStatement & s);
  void dialectTableHints() { if (hooks_.ddl.dialectTableHints) hooks_.ddl.dialectTableHints(*this); }
  void dialectInsertSourcePrefix(ModelStatement & s) { if (hooks_.stmt.dialectInsertSourcePrefix) hooks_.stmt.dialectInsertSourcePrefix(*this, s); }
  bool dialectInsertValues(ModelStatement & s) { return hooks_.stmt.dialectInsertValues ? hooks_.stmt.dialectInsertValues(*this, s) : false; }
  ModelStatement h2MergeInto(bool replace = false);
  const ModelTable *h2DuplicateKeyTarget_ = nullptr;
  bool specializedSelect(ModelStatement & s) { return hooks_.query.specializedSelect ? hooks_.query.specializedSelect(*this, s) : false; }
  void selectBeforeQuantifier(ModelStatement & s) { if (hooks_.query.selectBeforeQuantifier) hooks_.query.selectBeforeQuantifier(*this, s); }
  virtual void selectPrefix(ModelStatement &statement);
  void selectAfterProjections(ModelStatement & s, bool b) { if (hooks_.query.selectAfterProjections) hooks_.query.selectAfterProjections(*this, s, b); }
  void projections(std::vector<ModelProjection> &, bool selectList = false, bool nested = false);
  bool customWildcardProjection(ModelProjection & p, std::size_t o) { return hooks_.query.customWildcardProjection ? hooks_.query.customWildcardProjection(*this, p, o) : false; }
  bool historicalReadAhead() const { return hooks_.query.historicalReadAhead ? hooks_.query.historicalReadAhead(*this) : false; }
  void historicalReadClause(ModelStatement & s) { if (hooks_.query.historicalReadClause) hooks_.query.historicalReadClause(*this, s); }
  RelationId relation(ModelStatement &, ModelRelation);
  void afterSelectFrom(ModelStatement & s) { if (hooks_.query.afterSelectFrom) hooks_.query.afterSelectFrom(*this, s); }
  bool dialectGroupingClause(ModelStatement & s) { return hooks_.query.dialectGroupingClause ? hooks_.query.dialectGroupingClause(*this, s) : false; }
  void beforeSelectHaving(ModelStatement & s) { if (hooks_.query.beforeSelectHaving) hooks_.query.beforeSelectHaving(*this, s); }
  void fromPrimarySuffix(ModelTable & t) { if (hooks_.query.fromPrimarySuffix) hooks_.query.fromPrimarySuffix(*this, t); }
  std::optional<JoinKind> dialectJoinOperator(ModelRelation & r) { return hooks_.query.dialectJoinOperator ? hooks_.query.dialectJoinOperator(*this, r) : std::nullopt; }
  void beforeJoinCondition(ModelRelation & r) { if (hooks_.query.beforeJoinCondition) hooks_.query.beforeJoinCondition(*this, r); }
  bool dialectJoinCondition(ModelRelation & r) { return hooks_.query.dialectJoinCondition ? hooks_.query.dialectJoinCondition(*this, r) : false; }
  void distinctOnClause(ModelStatement &);
  void hierarchyClause(ModelStatement & s) { if (hooks_.query.hierarchyClause) hooks_.query.hierarchyClause(*this, s); }
  void rowPreferenceClause(ModelStatement & s) { if (hooks_.query.rowPreferenceClause) hooks_.query.rowPreferenceClause(*this, s); }
  void selectAfterBody(ModelStatement & s) { if (hooks_.query.selectAfterBody) hooks_.query.selectAfterBody(*this, s); }
  void beforeSelectOrder(ModelStatement & s) { if (hooks_.query.beforeSelectOrder) hooks_.query.beforeSelectOrder(*this, s); }
  virtual void pagination(ModelStatement &statement);
  void lockingRead(ModelStatement & s) { if (hooks_.query.lockingRead) hooks_.query.lockingRead(*this, s); }
  RowLockStrength postgresRowLockStrength();
  void queryOutputTail(ModelStatement & s) { if (hooks_.query.queryOutputTail) hooks_.query.queryOutputTail(*this, s); }
  virtual void queryTail(ModelStatement &s) { pagination(s); lockingRead(s); }
  bool tableAliasWithAS() const { return caps_.tableAliasWithAS; }
  virtual bool customAliasBoundary() const { return false; }
  void namedTableReference(ModelTable & t, bool allowWildcard, NameCompletionKind kind) { return hooks_.query.namedTableReference ? hooks_.query.namedTableReference(*this, t, allowWildcard, kind) : defaultNamedTableReference(t, allowWildcard, kind); }
  void defaultNamedTableReference(ModelTable & t, bool allowWildcard, NameCompletionKind kind);
  void tableRevision(ModelTable & t, bool rowSource) { if (hooks_.query.tableRevision) hooks_.query.tableRevision(*this, t, rowSource); }
  void tableRevisionAfterAlias(ModelTable & t, bool rowSource) { if (hooks_.query.tableRevisionAfterAlias) hooks_.query.tableRevisionAfterAlias(*this, t, rowSource); }
  bool dialectRowSourceAhead() const { return hooks_.query.dialectRowSourceAhead ? hooks_.query.dialectRowSourceAhead(*this) : false; }
  ModelTable dialectRowSource() { return hooks_.query.dialectRowSource ? hooks_.query.dialectRowSource(*this) : defaultDialectRowSource(); }
  ModelTable defaultDialectRowSource();
  std::optional<ModelTable> dialectLateralJoin() { return hooks_.query.dialectLateralJoin ? hooks_.query.dialectLateralJoin(*this) : std::nullopt; }
  void implicitRowSource(ModelTable & t, const std::unordered_set<std::string> & seen) { if (hooks_.query.implicitRowSource) hooks_.query.implicitRowSource(*this, t, seen); }
  ModelStatement update() { return hooks_.stmt.update ? hooks_.stmt.update(*this) : defaultUpdate(); }
  ModelStatement defaultUpdate();
  void columnList(std::vector<NamePart> &, bool declareAliases = false); void columnList(std::vector<std::string> &out, bool declareAliases = false) { std::vector<NamePart> raw; columnList(raw, declareAliases); out = canon(raw); }
  void writeValues(ModelStatement &, bool allowEmpty, bool multiple, bool explicitRow = false);
  void valueRows(ModelStatement &);
  void returning(ModelStatement &);
  IdentityOverride identityOverrideClause();
  struct SelectWith {
    std::size_t begin;
    bool recursive;
    std::vector<ModelStatement::CTE> ctes;
  };
  ModelStatement select(bool nested = false, bool embedded = false,
                   bool setOperand = false, bool mysqlParenthesizedResult = false,
                   std::size_t mySqlCteBase = std::string::npos, std::optional<SelectWith> prefix = {},
                   bool setDestinationAllowed = false);
  QueryId storeQuery(ModelStatement &&);
  bool queryAhead(std::size_t ahead = 0) const;
  bool mysqlParenthesizedScalarQueryAhead();
  std::optional<NamePart> alias(bool table);
  bool fullJoin() const { return caps_.fullJoin; }
  bool nullOrdering() const { return caps_.nullOrdering; }
  std::string_view requiredFromMessage() const { return hooks_.query.requiredFromMessage ? hooks_.query.requiredFromMessage(*this) : std::string_view{}; }
  virtual std::pair<std::string, int> binaryOperator() const;
  int precedence(std::string_view op) const { return hooks_.expr.precedence ? hooks_.expr.precedence(*this, op) : defaultPrecedence(op); }
  int defaultPrecedence(std::string_view op) const;
  void limitOffset(ModelStatement &statement, bool comma, bool all);
  void offsetFetch(ModelStatement &statement, bool requireOrder);
  void orderBy(ModelStatement &);
  OrderItem orderItem();
  ExprId arrayConstructor(bool named);
  ExprId limitValue() { return hooks_.query.limitValue ? hooks_.query.limitValue(*this) : defaultLimitValue(); }
  ExprId defaultLimitValue();

private:
  bool callAhead() const { return hooks_.stmt.callAhead ? hooks_.stmt.callAhead(*this) : at("CALL"); }
  ModelStatement callStatement() { return hooks_.stmt.callStatement ? hooks_.stmt.callStatement(*this) : defaultCallStatement(); }
  ModelStatement defaultCallStatement();
  ModelStatement sqlServerExecuteStatement();
  void sqlServerDynamicCallHeader(ModelStatement &);
  std::vector<SqlServerResultDefinition> sqlServerResultDefinitions();
  ModelStatement sqlServerUpdateStatistics();
  ModelStatement sqlServerCreateStatistics();
  ModelStatement sqlServerDropStatistics();
  QualifiedName sqlServerStatisticsName(std::size_t maximum);
  void sqlServerStatisticsOptions(std::vector<SqlServerStatisticsOption> &, bool create);
  void sqlServerStatisticsKeywords(std::initializer_list<std::string_view>);
  ModelStatement postgresStatisticsStatement();
  bool transactionAhead() const;
  bool sessionStatementAhead() const { return hooks_.stmt.sessionStatementAhead && hooks_.stmt.sessionStatementAhead(*this); }
  bool privilegeStatementAhead() const { return hooks_.stmt.privilegeStatementAhead && hooks_.stmt.privilegeStatementAhead(*this); }
  ModelStatement privilegeStatement() { return hooks_.stmt.privilegeStatement ? hooks_.stmt.privilegeStatement(*this) : defaultPrivilegeStatement(); }
  ModelStatement defaultPrivilegeStatement();
  ModelStatement sessionStatement() { return hooks_.stmt.sessionStatement ? hooks_.stmt.sessionStatement(*this) : defaultSessionStatement(); }
  ModelStatement defaultSessionStatement();
protected:
  void beforeWriteReturning(ModelStatement & s) { if (hooks_.stmt.beforeWriteReturning) hooks_.stmt.beforeWriteReturning(*this, s); }
private:
  void writeStatementTail(ModelStatement & s) { if (hooks_.stmt.writeStatementTail) hooks_.stmt.writeStatementTail(*this, s); }
  void oracleTransactionOptions(ModelTransaction &);
  ModelStatement oracleSessionStatement();
  ModelStatement oracleRoutineAlter();
  ModelStatement transactionStatement();
  bool setTransactionCharacteristicsAhead() const { return hooks_.stmt.setTransactionCharacteristicsAhead && hooks_.stmt.setTransactionCharacteristicsAhead(*this); }
  bool dialectTransactionCharacteristic(ModelTransaction & t) { return hooks_.stmt.dialectTransactionCharacteristic ? hooks_.stmt.dialectTransactionCharacteristic(*this, t) : false; }
  void noteTransactionOptions(const ModelTransaction & t) { if (hooks_.stmt.noteTransactionOptions) hooks_.stmt.noteTransactionOptions(*this, t); }
  void transactionCharacteristics(ModelTransaction &, bool start);
  ModelStatement preparedStatement();
  ModelStatement roleStatement();
  ModelTable jsonTableSource();
  bool sqliteJsonWalkAhead() const;
  ModelTable sqliteJsonWalkSource();
  bool sqlServerTableFunctionAhead() const;
  ModelTable sqlServerTableFunctionSource();
  enum class SqlServerHintSite { From, Insert, Update, Delete, Merge };
  bool sqlServerLegacyHintAhead(std::size_t = 0) const;
  void sqlServerTableHints(ModelTable &, SqlServerHintSite);
  std::vector<BasicJsonTableColumn<NamePart, QualifiedName>> jsonTableColumns(std::size_t &count);
  bool scalarWithAhead() const { return hooks_.expr.scalarWithAhead ? hooks_.expr.scalarWithAhead(*this) : false; }
  std::vector<ModelStatement::CTE> withClause(bool &recursive, std::size_t mySqlCteBase = std::string::npos,
                                                std::vector<BasicClickHouseScalar<std::string>> *scalars = nullptr);
  void postgresCteTraversal(ModelStatement::CTE &);
  bool duckDbLambdaAhead() const;
  std::uint32_t lambdaReference(const QualifiedName &) const;
  void noteLambdaLocals();
  using LambdaScope = std::vector<DuckDbLambdaParameter<NamePart>>;
  std::vector<LambdaScope> lambdaScopes_;
  std::uint32_t nextLambdaSymbol_ = 0;
  bool duckDbColumnLambdaBody_ = false;
  std::size_t lambdaVisibleFrom_ = 0;
  QueryId nestedCteBody();
  QueryId fabricCteBody();
  QueryId postgresCteBody();
  bool derivedTableAhead();
  bool tableQueryAhead(std::size_t ahead = 0) const;
  bool valuesQueryAhead(std::size_t ahead = 0) const;
  int setPrecedence() const;
  void setTail(ModelStatement &, int, bool mysqlOuterResult, std::size_t mySqlCteBase, bool setDestinationAllowed);
  ModelStatement ddl();
  void duckDbCreateMacro(ModelStatement &, ModelDdl &);
  void duckDbDropMacro(ModelDdl &);
  ObjectKind objectKind();
  void postgresCreateType(ModelDdl &); void postgresExcludeConstraint(BasicConstraint<std::string, std::vector<std::string>> &, BasicPgConstraintDetails<std::string> &);
  ColumnVisibility columnVisibility();
  void referenceTail(BasicConstraint<std::string, std::vector<std::string>> &);
  void postgresKeyColumns(std::vector<NamePart> &, std::optional<SourceRange> &temporal, bool foreign); bool postgresCtasColumnListAhead() const;
  void oracleDomainIndex(ModelDdl &);
  void oracleModifyConstraint(const ModelDdl &, BasicAlterAction<std::string, std::vector<std::string>> &);
  void oracleIndexDdl(ModelDdl &, OracleIndexOperation);
  std::optional<ModelOracleIndex::Option> oracleIndexOption(OracleIndexOperation, bool subpartition);
  void oraclePartitionSpec(ModelDdl &);
  bool oraclePartitionAlter(ModelDdl &);
  OraclePartitionBound oraclePartitionDatum(bool maximumAllowed);
  std::vector<OraclePartitionBound> oraclePartitionTuple(bool maximumAllowed);
  std::vector<std::vector<OraclePartitionBound>> oraclePartitionListValues(bool grouped, std::size_t keyWidth = 1);
  OraclePartitionKey<NamePart> oraclePartitionKey(const ModelDdl &, bool subpartition);
  OraclePartitionDescriptor<NamePart> oraclePartitionDescriptor(const OraclePartitionKey<NamePart> &,
                                                                 bool subpartition, bool named);
  OraclePartitionQuantity<NamePart> oraclePartitionQuantity();
  std::vector<NamePart> oraclePartitionTablespaces();
  IndexElement mysqlIndexKey(const ModelDdl & owner, bool special, bool alter, bool alreadyMultiValued) { return hooks_.ddl.mysqlIndexKey ? hooks_.ddl.mysqlIndexKey(*this, owner, special, alter, alreadyMultiValued) : defaultMysqlIndexKey(owner, special, alter, alreadyMultiValued); }
  IndexElement defaultMysqlIndexKey(const ModelDdl & owner, bool special, bool alter, bool alreadyMultiValued);
  ExprId tiDbIndexPredicate(const ModelDdl &owner);
  void tableIndexMethod(BasicTableIndex<std::string> &);
  bool mysqlUniqueIndexAhead(std::size_t offset = 0) const;
  void mysqlKeyOptions(BasicTableIndex<std::string> &);
  void tiDbIndexOptions(const ModelDdl &, BasicTableIndex<std::string> &);
  std::optional<MySqlIndexVisibility> mysqlIndexVisibility(bool required, bool suggest = true);
  std::optional<BasicMySqlSpecialIndex<NamePart>> mysqlSpecialIndex();
  void mysqlSpecialIndexOptions(BasicMySqlSpecialIndex<NamePart> &);
  virtual bool createDialectDdl(ModelStatement &, ModelDdl &) { return false; }
  bool createDialectNamespace(ModelDdl & ddl) { return hooks_.ddl.createDialectNamespace ? hooks_.ddl.createDialectNamespace(*this, ddl) : false; }
  void alterDialectPrefix(ModelDdl & ddl) { if (hooks_.ddl.alterDialectPrefix) hooks_.ddl.alterDialectPrefix(*this, ddl); }
  bool alterDialectTableAction(const ModelDdl & ddl, BasicAlterAction<std::string, std::vector<std::string>> & a) { return hooks_.ddl.alterDialectTableAction ? hooks_.ddl.alterDialectTableAction(*this, ddl, a) : false; }
  bool alterDialectTableOption(ModelDdl & ddl) { return hooks_.ddl.alterDialectTableOption ? hooks_.ddl.alterDialectTableOption(*this, ddl) : false; }
  virtual bool alterDialectDdl(ModelStatement &, ModelDdl &) { return false; }
  bool alterColumnTypeOption(BasicAlterAction<std::string, std::vector<std::string>> & a) { return hooks_.ddl.alterColumnTypeOption ? hooks_.ddl.alterColumnTypeOption(*this, a) : false; }
  void alterDdl(ModelStatement &, ModelDdl &);
  void postgresPartitionSpec(ModelDdl &);
  void postgresInheritanceClause(ModelDdl &);
  ModelStatement refreshMaterializedView() { return hooks_.stmt.refreshMaterializedView ? hooks_.stmt.refreshMaterializedView(*this) : defaultRefreshMaterializedView(); }
  ModelStatement defaultRefreshMaterializedView();
  ModelStatement postgresExtensionStatement();
  void postgresPartitionLink(ModelDdl &, bool creating);
  PgPartitionBounds postgresPartitionBounds();
  bool postgresTableControl(const ModelDdl &, BasicAlterAction<std::string, std::vector<std::string>> &);
  void postgresMoveAllTables(ModelDdl &);
  void mysqlViewHeader(ModelDdl &, bool altering = false);
  void oracleViewHeader(ModelDdl &);
  void oracleViewColumns(ModelDdl &, ModelOracleView &);
  void oracleViewFields(const ModelDdl &, std::vector<NamePart> &, const QualifiedName *parent = nullptr);
  void oracleViewKey(const ModelDdl &, ModelOracleView &, std::optional<NamePart> inlineAlias = {});
  void oracleViewDefinition(ModelStatement &, ModelDdl &);
  void oracleAlterView(ModelDdl &);
  void oracleMaterializedOptions(ModelOracleView &, bool altering);
  void offerOracleViewKeywords(std::initializer_list<std::string_view>);
  void postgresCreateNamespace(ModelDdl &);
  void postgresSchemaElements(ModelPgNamespace &, const ModelDdl &);
  void postgresAlterNamespace(ModelDdl &);
  void postgresAlterType(ModelDdl &);
  PostgresEnumLabel postgresEnumLabel();
  void postgresDropDatabase(ModelDdl &);
  void postgresDatabaseOptions(ModelPgNamespace &, bool altering);
  BasicPgRoleReference<NamePart> postgresNamespaceOwner();
  PgRoleSetting postgresStoredSetting();
  void postgresViewOptions(ModelDdl &, bool altering = false);
  void postgresAlterView(ModelDdl &);
  void viewDefinition(ModelStatement &, ModelDdl &);
  void spannerViewDefinition(ModelStatement &, ModelDdl &);
  void materializedViewOptions(ModelDdl & ddl) { if (hooks_.ddl.materializedViewOptions) hooks_.ddl.materializedViewOptions(*this, ddl); }
  void sqlServerAlterIndex(ModelDdl &);
  SqlServerIndexWait sqlServerLowPriorityWait();
  void sqlServerTableSwitch(ModelDdl &);
  ModelStatement sqlServerPartitionDdl();
  void sqlServerTablePlacement(ModelDdl &);
  ExprId sqlServerPartitionValue();
  ExprId sqlServerSequenceValue();
  bool mysqlTableMaintenance(BasicAlterAction<std::string, std::vector<std::string>> &);
  ModelStatement mySqlInnoDbTablespace();
  void commentDialectTarget(ModelDdl & ddl) { if (hooks_.ddl.commentDialectTarget) hooks_.ddl.commentDialectTarget(*this, ddl); }
  bool dropDialectDdl(ModelDdl & ddl) { return hooks_.ddl.dropDialectDdl ? hooks_.ddl.dropDialectDdl(*this, ddl) : false; }
  void dropDdl(ModelDdl &);
  std::optional<ObjectKind> routineDdlObject();
  void truncateDdl(ModelDdl &);
  void renameDdl(ModelDdl &);
  void sequenceOptions(ModelDdl & ddl, bool alter = false) { return hooks_.ddl.sequenceOptions ? hooks_.ddl.sequenceOptions(*this, ddl, alter) : defaultSequenceOptions(ddl, alter); }
  void defaultSequenceOptions(ModelDdl & ddl, bool alter);
  void mysqlPartition(ModelDdl &);
  void mysqlPartitionDefinitions(std::vector<PartitionDefinition<NamePart>> &,
                                 std::optional<PartitionMethod> &, std::optional<std::size_t>,
                                 bool allowSubpartitions, bool columnList);
  bool mysqlPartitionAlter(ModelDdl &, bool afterComma = false);
  void mysqlPartitionSelection(ModelTable &);
  void oraclePartitionSelection(ModelTable &);
  bool tableIndexHintAhead() const;
  void tableIndexHints(ModelTable &, bool deleteTarget);
  PartitionValue mysqlPartitionValue(bool allowMaximum);
  void yugabytePrimaryKey(BasicConstraint<std::string, std::vector<std::string>> &);
  bool yugabyteTabletOption(ModelDdl &);
  bool yugabyteHashIndexGroup(ModelDdl &);
  bool distributionOption(ModelDdl &, bool alter = false);
  bool tiDbTtlOption(ModelDdl &, bool alter = false);
  void noteTiDbTtlOptions(const ModelDdl &);
  void tableGroupSharding(ModelDdl &);
  void requireOracleExistenceGuard(ObjectKind);
  ModelStatement merge();
  bool h2MergeUsingAhead() const;
  bool mysqlInsertRowQueryAhead() const;
  enum class InsertVerb { Insert, Replace, CockroachUpsert, NativeUpsert };
  ModelStatement insert(InsertVerb verb = InsertVerb::Insert);
  ModelStatement deleteStatement();
  ExprId assignmentValue();
  void conflict(ModelStatement &);
  struct OpenGaussConflictScope {
    const ModelTable &target;
    std::vector<ExprId> values;
  };
  OpenGaussConflictScope *openGaussConflict_ = nullptr;
  void conflictArm(ModelConflict &);
  void dmlTail(ModelStatement &, bool allowLimit);
  void clickHouseOrderFill(OrderItem &);
  void clickHouseInterpolate(ModelStatement &);
  bool oracleBulkSelectAhead() const;
  void oracleOutputTargets(std::vector<ExprId> &, bool collect);
  void duckDbWildcardModifiers(ModelProjection &, bool nested = false);
  ExprId duckDbColumnSelector();
  void fromClause(ModelStatement &);
  RelationId joinedTable(ModelStatement &, RelationId preceding = 0, std::unordered_set<std::string> *aliases = nullptr);
  bool sqliteJoinOperator(JoinKind &, bool &natural, bool &comma);
  RelationId tableFactor(ModelStatement &, RelationId preceding = 0, std::unordered_set<std::string> *aliases = nullptr);
  void endStatement(bool nested = false);
  void sqlServerQueryHints(ModelStatement &);

  ModelTable table(JoinKind kind, bool updateTarget=false, bool allowDeleteWildcard=false,
                    SqlServerHintSite hintSite=SqlServerHintSite::From, bool rowSource=false);
  bool pivotAhead() const;
  bool oracleFlashbackAhead() const;
  bool tiDbSnapshotAhead() const;
  void tiDbSnapshotNote(TiDbSnapshotCompletion, std::initializer_list<const char *>);
  void tiDbTableSnapshot(ModelTable &, bool beforeAlias);
  TiDbSnapshot tiDbSnapshotClause();
  bool tiDbSnapshotExpression_ = false;
  void oracleFlashbackClause(ModelTable &, bool readable);
  void pivotClause(ModelTable &);
  bool unpivotAhead() const;
  void unpivotClause(ModelTable &);
  void rowMatchClause(ModelTable &);
  PostgresRowFunction postgresRowFunctionAhead() const;
  bool postgresTableFunctionAhead() const;
  ModelTable postgresTableFunctionSource();
  bool postgresMultiUnnest(ExprId);
  ModelTable finishPostgresTableFunction(ModelTable, std::shared_ptr<ModelPostgresTableFunction>, std::size_t);
  void postgresFunctionColumns(std::vector<ModelPostgresTableFunction::Column> &, NamePart);
  ModelTable postgresFunctionSource(PostgresRowFunction);
  ClickHouseSampleRatio clickHouseSampleRatio();
};
std::unique_ptr<Parser> createParser(Compilation &compilation);
bool mysqlLoadableFunctionAhead(const std::vector<Token> &,std::size_t at);
std::optional<bool> postgresBooleanOption(std::string_view value);
std::string asciiUpper(std::string_view value);
} // namespace quesail::sql::compiler
