// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "dialect_spec.hpp"
#include <cstdint>
#include <string_view>

namespace quesail::sql::compiler {

/**
 * Core reference dialect engines used strictly for canonical type/catalog
 * delegation (resolveDeclaredType, catalogTypeFromText, builtinOperator,
 * featureStatus) and exact native-mode profile checks inside frontend code.
 */
enum class CoreReferenceEngine {
  Postgres,
  MySql,
  MariaDb,
  Oracle,
  SqlServer,
  H2,
  SparkSql,
  Snowflake,
  Trino,
};

/**
 * Orthogonal type-system and numeric/string typing traits shared by types.cpp
 * and type_inference*.cpp. Derived from DialectFamily + per-dialect and
 * per-extension overrides so frontend logic avoids scattering Dialect:: checks.
 */
struct DialectTypeTraits {
  // Boolean & null semantics
  bool strictBooleanType = false;
  bool emptyStringIsNull = false;
  bool concatPropagatesNull = true;
  bool sqliteAffinityTyping = false;

  // Integer / numeric / binary capabilities
  bool supportsUnsignedIntegers = false;
  bool supportsTinyIntAsBool = false;
  bool tinyIntIsUnsigned = false;
  bool supportsInt248Aliases = true;
  bool supportsPgSerial = false;
  bool supportsOracleNumber = false;
  bool supportsMoneyType = false;
  bool supportsDecfloat = false;
  bool bitIsUnsignedOneBitInt = false;
  bool integerDivisionIsFloat = false;
  bool resetsDecimalParamsOnCast = false;
  bool rejectsFloatPrecision = false;
  bool acceptsOracleStarPrecision = false;
  bool supportsOpaqueOracleTinyInt = false;
  bool supportsZeroFillModifier = false;
  int defaultDecimalPrecision = 0; // 0 = unspecified/arbitrary precision
  int maxDecimalPrecision = 38;
  int minDecimalScale = 0;
  int maxDecimalScale = 38;

  // Temporal semantics
  bool dateIsTimestamp = false;
  bool timestampIsRowversion = false;
  bool supportsIntervalType = false;
  bool supportsSmallDatetime = false;
  bool usesZeroDefaultTimestampPrecision = false;
  int maxTimestampPrecision = 6;

  // Character / string / collection semantics
  bool supportsNvarchar = false;
  bool supportsVarCharMax = false;
  bool supportsStringTypeAlias = false;
  bool supportsTypedArrays = false;
  bool usesUtf16CharLength = false;
  bool charLengthInCharacters = false;
  bool preservesFixedLengthOnCast = true;
  int maxCharLength = 0;     // 0 = no fixed frontend limit
  int maxVarCharLength = 0;  // 0 = no fixed frontend limit
  int maxNCharLength = 0;    // 0 = no fixed frontend limit

  // Engine type-system & inference policy traits
  bool hasPinotSchemaTypes = false;
  bool hasKsqlDbTypes = false;
  bool hasVoltDbTypes = false;
  bool hasYdbTypes = false;
  bool hasFirebirdTypeExtensions = false;
  bool hasCubridCollections = false;
  bool hasGoogleSqlTypeSystem = false;
  bool supportsDorisStructExtension = false;
  bool hasH2TypeSystem = false;
  bool hasDerbyTypeRules = false;
  bool hasAccessTypeRules = false;
  bool hasTiDbTypeRules = false;
  bool hasMySqlCoreCastRules = false;
  bool hasMariaDbTypeSystem = false;
  bool hasSnowflakeTypeSystem = false;
  bool hasCassandraTypeRules = false;
  bool hasFlinkTimestampTypes = false;
  bool hasQuestDbTypeSystem = false;
  bool hasIoTDbIntAliases = false;
  bool hasCnosDbBigintAlias = false;
  bool hasInformixSerialTypes = false;
  bool hasSapHanaSecondDate = false;
  bool hasPhoenixTypeRules = false;
  bool hasDatabendTypeRules = false;
  bool hasDremioVariantType = false;
  bool hasDb2Decfloat = false;
  bool hasTrinoTypeSystem = false;
  bool hasSparkSqlTypeSystem = false;
  bool hasNetezzaTypeRules = false;
  bool hasHsqlDbTypeRules = false;
  bool hasDrillTypeRules = false;
  bool hasTdengineKeywordArgs = false;
  bool hasInfluxDb3Gapfill = false;
  bool hasTeradataKeywordArgs = false;
  bool preservesTypedLiteralSqlType = false;
  bool allowsEmptyEscapeString = false;
  bool usesByteLengthEscape = false;
  bool supportsMySqlNativeJson = false;
  bool allowsMySqlJsonOps = false;
  bool isMySqlOrMariaDb = false;
  bool supportsMySqlWindowArgChecks = false;
  bool requiresPositiveNthValue = true;
  bool forbidsNullNtile = false;
  bool forbidsNullNthValue = false;
  bool supportsNvlAndNvl2 = false;
  bool supportsDynamicNow = false;
  bool hasTypedRowOrStructLiterals = false;
  bool isTimesTenFamily = false;
  bool isFireboltFamily = false;
};

/**
 * Orthogonal SQL conversion, pagination, DDL, and cross-dialect rewrite traits
 * shared by conversion*.cpp.
 */
struct DialectConversionTraits {
  // Pagination & tableless SELECT
  bool supportsLimitOffset = false;
  bool supportsTopClause = false;
  bool supportsFetchFirst = false;
  bool supportsDualFrom = false;

  // Null-handling & date/time scalar functions
  bool supportsIfNull = false;
  bool supportsCoalesce = true;
  bool supportsNvl = false;
  bool supportsIsNullFunc = false;
  bool supportsNowFunc = false;
  bool supportsSysdate = false;
  bool supportsLenFunc = false;

  // Key generation / DML / upsert / query clauses
  bool supportsAutoIncrement = false;
  bool supportsIdentityColumn = false;
  bool supportsSequenceNextval = false;
  bool supportsSequenceObject = false;
  bool supportsCreateSequenceIfNotExists = false;
  bool supportsOnConflict = false;
  bool supportsOnDuplicateKey = false;
  bool supportsReturning = false;
  bool supportsReturningInto = false;
  bool supportsQualify = false;
  bool supportsDeleteUsing = false;
  bool supportsDeleteMultiFrom = false;
  bool supportsGenerateSeries = false;
  bool supportsValueConstructor = false;
  bool supportsBatchGoSeparator = false;
  bool supportsSlashBlockTerminator = false;
  bool supportsNullSafeEqualOp = false;
  bool supportsDistinctFrom = true;
  bool emptyStringIsNull = false;
  bool supportsRecursiveWith = true;
  bool supportsSqliteMaintenance = false;

  // Conversion policy & cross-dialect compatibility traits
  bool nullsSortLastUnconditionally = false;
  bool supportsExplicitNullOrderingConversion = false;
  bool supportsGroupingSetsConversion = false;
  bool supportsWindowExclusionConversion = false;
  bool blocksUnprovedCrossProductCast = false;
  bool supportsSequenceConversion = false;
  bool ascendingNullsFirstHistorical = false;
  bool hasNativeNullSafePredicate = false;
  bool isClickHouseAnalytics = false;
  bool isDuckDbAnalytics = false;
  bool supportsDateTruncTarget = false;
  bool supportsMySqlAccountAndReplication = false;
  bool supportsMySqlBinlogInspection = false;
  bool supportsMySqlIntersectExceptVersionCheck = false;
  bool supportsMySqlDelayedTarget = true;
  bool supportsMySqlNullIfAndCoalesceChecks = false;
  bool supportsMySqlCharacterConvertNote = false;
  bool supportsMySqlDecimalCaseScaleCheck = false;
  bool supportsNativeMySqlArrayIndex = false;
  bool usesMySqlSignedIntegerCast = false;
  bool usesMySqlDefaultVarcharAndDatetime = false;
  bool supportsMariaDbSequenceSemantics = false;
  bool supportsMariaDbEmptyTrimBehavior = false;
  bool supportsTiDbPartialIndexCheck = false;
  bool requiresNativeTrinoExplainAndDdl = false;
  bool supportsTrinoCrossEngineCheck = false;
  bool supportsH2AtLocalVersionCheck = false;
  bool supportsH2BooleanTarget = false;
  bool supportsH2TruthTestTarget = false;
  bool supportsDateLiteralTarget = true;
  bool supportsCountFilterToCaseTarget = false;
  bool supportsDistinctOnOrderNullsNote = false;
  bool supportsOracleCompatPackageDdl = false;
  bool appendsSlashAfterPackageSpec = false;
  bool usesSqlServerLenSemantics = false;
  bool usesYdbAnsiLexerToggle = false;
  bool endsPinotRequestBatch = false;

  // Lexical / literal spellings
  IdentifierQuoteStyle quoteStyle = IdentifierQuoteStyle::DoubleQuote;
  std::string_view concatOperator = "||";
  std::string_view boolTrueLiteral = "TRUE";
  std::string_view boolFalseLiteral = "FALSE";
  std::string_view sequenceNoCacheSpelling = "NO CACHE";
  std::uint16_t maxCoalesceArgs = 0; // 0 = unlimited
};

/**
 * Orthogonal lexical & syntactic parser capabilities shared by parser.cpp and
 * parser_dialect_bridge.cpp.
 */
struct DialectParserTraits {
  // Quoting & lexical forms
  bool supportsDollarQuotes = false;
  bool supportsDoubleColonCast = false;
  bool supportsBracketIdent = false;
  bool supportsBacktickIdent = false;
  bool supportsPipeConcat = true;
  bool supportsSpecialIdentChars = false;
  bool allowsEmptyIdentifierName = false;
  bool supportsSqliteLooseKeywords = false;

  // Operators & predicates
  bool supportsIlike = false;
  bool supportsRegexp = false;
  bool supportsRlike = false;
  bool supportsSimilarTo = false;
  bool supportsGlobOperator = false;
  bool supportsOracleOuterJoinPlus = false;
  bool supportsNullSafeEqualOp = false;
  bool supportsColonAssign = false;

  // Clause & statement forms
  bool supportsConnectBy = false;
  bool supportsTopPercent = false;
  bool supportsTableHints = false;
  bool supportsMySqlIndexHints = false;
  bool supportsAtLocalVars = false;
  bool supportsHashTempTables = false;
  bool supportsReturning = false;
  bool supportsReturningInto = false;
  bool supportsSqlServerOutputClause = false;
  bool supportsQualifyClause = false;
  bool supportsPrewhere = false;
  bool supportsSettingsClause = false;
  bool supportsTrailingComma = false;
  bool supportsArraySubscript = false;
  bool supportsStructLiteral = false;
  bool supportsAsOnDerivedTable = true;
  bool supportsDistinctOn = false;
  bool supportsLateral = false;
  bool supportsApplyOperator = false;
  bool supportsBatchGo = false;
  bool supportsDualTable = false;
  bool supportsRecursiveKeyword = true;
  bool supportsCteMaterializedHint = false;
  bool supportsOnConflict = false;
  bool supportsOnDuplicateKey = false;
  bool supportsSqlJsonValueQuery = false;

  // Engine-specific syntactic policy traits
  bool treatsLocalTimeAsIdentInSqlServer = false;
  bool supportsTrinoStarPath = false;
  bool hasCubridParserRules = false;
  bool supportsMySqlOrMariaDbBinary = false;
  bool supportsMySqlOrTiDbOption = false;
  bool supportsPriorConnectByPrefix = false;
  bool supportsOpenGaussConnectByPseudoColumns = false;
  bool hasGoogleSqlParserRules = false;
  bool hasSparkSqlSignedLiterals = false;
  bool hasH2ParserRules = false;
  bool hasHsqlDbParserRules = false;
  bool hasMariaDbParserRules = false;
  bool hasTiDbParserRules = false;
  bool hasSnowflakeParserRules = false;
  bool hasTrinoParserRules = false;
  bool hasMonetDbParserRules = false;
  bool hasImpalaStringPath = false;
  bool hasMySqlCoreOffsetLimit = false;
  bool supportsMySqlUnversionedArrayIndex = true;
  bool parsesBooleanKeywordLiterals = true;
  bool allowsLagLeadThreeArgs = true;
  bool allowsLagLeadUnboundedArgs = false;
  bool requiresStrictMysqlLikeOrRegExp = true;
  bool allowsMySqlDistinctCountCheck = true;
  bool allowsNowPrecision = true;
  bool allowsSqliteOrH2BlobLiteral = false;
  bool allowsFirebirdOrMonetDbHexLiteral = false;
  bool allowsRowTupleConstructor = false;
  bool allowsBracketArrayConstructor = false;
  bool allowsPortableComparisonPredicates = false;
  bool requiresDerivedTableAlias = true;
  bool supportsMatchRecognize = false;
  bool allowsUnparenthesizedValuesRow = false;
  bool supportsTrailingQualify = false;
  bool allowsDerivedColumnAliases = false;
  bool quotedIdentPreservesCase = true;
  bool unquotedIdentFoldsUpper = false;
  bool unquotedIdentFoldsLower = false;
  bool supportsCommaJoinLateral = false;
};

/**
 * Orthogonal lexical scanning traits used by lexer.cpp. Derived from
 * DialectProfile so lexer.cpp avoids direct Dialect:: branching.
 */
struct DialectLexerTraits {
  bool isPostgres = false;
  bool isMySql = false;
  bool isExactMySql = false;
  bool isNativeMySql = false;
  bool isTiDb = false;
  bool isOracle = false;
  bool isSqlServer = false;
  bool isSqlite = false;
  bool isGoogleSql = false;
  bool isSparkSql = false;
  bool isFlink = false;
  bool isCassandra = false;
  bool isMonetDb = false;
  bool isH2 = false;
  bool isYdb = false;
  bool isDrill = false;
  bool isPinot = false;
  bool isCubrid = false;
  bool isSqlAnywhere = false;
  bool isKsqlDb = false;
  bool isNetezza = false;
  bool isVoltDb = false;
  bool isCouchbase = false;
  bool isSnowflake = false;
  bool isImpala = false;
  bool isDatabend = false;
  bool isFirebird = false;
  bool isAccess = false;
  bool isIoTDbTree = false;
  bool isTrino = false;
  bool isDb2 = false;
  bool isInformix = false;
  bool isQuestDb = false;
  bool isTdengine = false;
  bool isInfluxDb3 = false;
  bool isTeradata = false;
  bool isExasol = false;
  bool isSapHana = false;
  bool isHsqlDb = false;
  bool isVertica = false;
  bool isFireboltFamily = false;

  // Derived lexical capabilities
  bool supportsDollarDigitParam = false;
  bool supportsDollarIdentParam = false;
  bool supportsQuestionParam = false;
  bool supportsHexBlobXQuote = false;
  bool supportsNumericDurationSuffix = false;
  bool supportsArrowJsonOp = false;
  bool supportsDoubleArrowJsonOp = false;
  bool supportsBacktickIdentifier = false;
  bool supportsBracketIdentifier = false;
  bool supportsDoubleQuoteIdentByDefault = true;
  bool supportsColonParameter = false;
  bool supportsAlternativeQuote = false;
  bool supportsAtSymbolToken = false;
  bool supportsBracketOperatorTokens = false;
  bool supportsEscapeFormFeedAndUnicode = false;
};

/**
 * Orthogonal DML, DDL, and query-extension syntax traits used by dml.cpp,
 * ddl*.cpp, and query_extensions.cpp. Derived from DialectProfile so those
 * syntax-layer files avoid direct Dialect:: branching.
 */
struct DialectParserSyntaxTraits {
  bool isPostgres = false;
  bool isMySql = false;
  bool isExactMySql = false;
  bool isMariaDb = false;
  bool isTiDb = false;
  bool isOceanBase = false;
  bool isOracle = false;
  bool isSqlServer = false;
  bool isSqlite = false;
  bool isH2 = false;
  bool isHsqlDb = false;
  bool isDb2 = false;
  bool isDerby = false;
  bool isFirebird = false;
  bool isTrino = false;
  bool isGoogleSql = false;
  bool isFlink = false;
  bool isCassandra = false;
  bool isCubrid = false;
  bool isImpala = false;
  bool isDatabend = false;
  bool isAccess = false;
  bool isSapHana = false;
  bool isTdengine = false;
  bool isCnosDb = false;
  bool isIoTDbTable = false;
  bool isNetezza = false;

  // Derived profile-aware syntax capabilities (dialect + extension)
  bool isNativePostgres = false;
  bool isCorePostgres = false;
  bool isNativeMySql = false;
  bool isNativeOracle = false;
  bool isNativeSqlServer = false;
  bool isMySqlOrMariaDb = false;
  bool isCoreMySqlOrMariaDb = false;
  bool isOracleNonDameng = false;
  bool supportsWithRecursive = false;
  bool supportsCteMaterialized = false;
  bool supportsPositionedCurrentOf = false;
  bool supportsNamedWindows = false;
  bool supportsWindowExclude = false;
  bool supportsWindowFilter = false;
  bool supportsTableQuery = false;
  bool supportsValuesQuery = false;
  bool supportsInsertConflictTargets = false;
  bool supportsPostgresDropDatabase = false;
  bool supportsTimeZoneTypeModifier = false;
  bool allowsMinusOperator = false;
  bool supportsSetOperandParens = true;
  bool supportsOpenGaussLargeSequence = false;
  bool supportsIncrementalMaterializedView = false;
  bool supportsOpenGaussIndexPartitionScope = false;
  bool supportsOracleStyleMergeConditions = false;
  bool supportsOrderSiblingsBy = false;
  bool supportsOracleBulkSelect = false;
};

Dialect referenceEngineDialect(CoreReferenceEngine engine) noexcept;
DialectProfile referenceEngineProfile(CoreReferenceEngine engine,
                                      SqlExtension ext = SqlExtension::None) noexcept;
bool isExactReferenceEngine(DialectProfile profile, CoreReferenceEngine engine) noexcept;

DialectTypeTraits dialectTypeTraits(DialectProfile profile) noexcept;
DialectTypeTraits dialectTypeTraits(Dialect dialect) noexcept;

DialectConversionTraits dialectConversionTraits(DialectProfile profile) noexcept;
DialectConversionTraits dialectConversionTraits(Dialect dialect) noexcept;

DialectParserTraits dialectParserTraits(DialectProfile profile) noexcept;
DialectParserTraits dialectParserTraits(Dialect dialect) noexcept;

DialectLexerTraits lexerDialectTraits(DialectProfile profile) noexcept;
DialectLexerTraits lexerDialectTraits(Dialect dialect) noexcept;

DialectParserSyntaxTraits syntaxDialectTraits(DialectProfile profile) noexcept;
DialectParserSyntaxTraits syntaxDialectTraits(Dialect dialect) noexcept;

} // namespace quesail::sql::compiler
