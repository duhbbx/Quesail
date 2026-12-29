// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dialect_manifest_builders.hpp"
#include "quesail/sql/compiler/dialect_builtin_manifest.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/lexical_rules.hpp"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace quesail::sql::compiler {
namespace {

std::string lowerAsciiKey(std::string_view sv) {
  std::string out(sv);
  for (char &ch : out) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return out;
}

std::string_view internManifestString(std::string_view text) {
  static std::mutex mu;
  static std::unordered_set<std::string> pool;
  std::lock_guard<std::mutex> lock(mu);
  auto [it, inserted] = pool.emplace(text);
  (void)inserted;
  return *it;
}

std::string_view quoteStyleName(IdentifierQuoteStyle style) noexcept {
  switch (style) {
  case IdentifierQuoteStyle::DoubleQuote: return "double";
  case IdentifierQuoteStyle::Backtick: return "backtick";
  case IdentifierQuoteStyle::Bracket: return "bracket";
  }
  return "unknown";
}

std::string formatAuditValue(bool v) { return v ? "true" : "false"; }
std::string formatAuditValue(int v) { return std::to_string(v); }
std::string formatAuditValue(std::uint16_t v) { return std::to_string(static_cast<unsigned>(v)); }
std::string formatAuditValue(IdentifierQuoteStyle v) { return std::string(quoteStyleName(v)); }
std::string formatAuditValue(std::string_view v) { return std::string(v); }

Dialect referenceDialectForFamily(DialectFamilyBase family) noexcept {
  switch (family) {
  case DialectFamilyBase::AnsiSql: return Dialect::H2;
  case DialectFamilyBase::MySqlFamily: return Dialect::MySQL;
  case DialectFamilyBase::PostgresFamily: return Dialect::PostgreSQL;
  case DialectFamilyBase::OracleFamily: return Dialect::Oracle;
  case DialectFamilyBase::TsqlFamily: return Dialect::SQLServer;
  case DialectFamilyBase::SqliteFamily: return Dialect::SQLite;
  case DialectFamilyBase::OlapFamily: return Dialect::Trino;
  case DialectFamilyBase::StreamingCqlFamily: return Dialect::Flink;
  case DialectFamilyBase::LegacyEnterpriseFamily: return Dialect::Db2;
  }
  return Dialect::H2;
}

struct BuiltinIdentityEntry {
  Dialect dialect;
  DialectFamilyBase family;
  const char *displayName;
};

constexpr BuiltinIdentityEntry kBuiltinIdentities[] = {
    {Dialect::MySQL, DialectFamilyBase::MySqlFamily, "MySQL"},
    {Dialect::PostgreSQL, DialectFamilyBase::PostgresFamily, "PostgreSQL"},
    {Dialect::Oracle, DialectFamilyBase::OracleFamily, "Oracle"},
    {Dialect::SQLite, DialectFamilyBase::SqliteFamily, "SQLite"},
    {Dialect::SQLServer, DialectFamilyBase::TsqlFamily, "SQL Server"},
    {Dialect::MariaDB, DialectFamilyBase::MySqlFamily, "MariaDB"},
    {Dialect::OceanBase, DialectFamilyBase::MySqlFamily, "OceanBase"},
    {Dialect::TiDB, DialectFamilyBase::MySqlFamily, "TiDB"},
    {Dialect::H2, DialectFamilyBase::AnsiSql, "H2"},
    {Dialect::Db2, DialectFamilyBase::LegacyEnterpriseFamily, "IBM Db2"},
    {Dialect::Firebird, DialectFamilyBase::LegacyEnterpriseFamily, "Firebird"},
    {Dialect::Trino, DialectFamilyBase::OlapFamily, "Trino"},
    {Dialect::SparkSql, DialectFamilyBase::OlapFamily, "Spark SQL"},
    {Dialect::GoogleSql, DialectFamilyBase::OlapFamily, "GoogleSQL"},
    {Dialect::Snowflake, DialectFamilyBase::OlapFamily, "Snowflake"},
    {Dialect::Impala, DialectFamilyBase::OlapFamily, "Apache Impala"},
    {Dialect::Dremio, DialectFamilyBase::OlapFamily, "Dremio"},
    {Dialect::Databend, DialectFamilyBase::OlapFamily, "Databend"},
    {Dialect::Kylin, DialectFamilyBase::OlapFamily, "Apache Kylin"},
    {Dialect::SapHana, DialectFamilyBase::LegacyEnterpriseFamily, "SAP HANA"},
    {Dialect::Phoenix, DialectFamilyBase::OlapFamily, "Apache Phoenix"},
    {Dialect::Informix, DialectFamilyBase::LegacyEnterpriseFamily, "Informix"},
    {Dialect::Vertica, DialectFamilyBase::OlapFamily, "Vertica"},
    {Dialect::Teradata, DialectFamilyBase::OlapFamily, "Teradata"},
    {Dialect::Exasol, DialectFamilyBase::OlapFamily, "Exasol"},
    {Dialect::QuestDb, DialectFamilyBase::StreamingCqlFamily, "QuestDB"},
    {Dialect::InfluxDb3, DialectFamilyBase::StreamingCqlFamily, "InfluxDB 3"},
    {Dialect::CnosDb, DialectFamilyBase::StreamingCqlFamily, "CnosDB"},
    {Dialect::Tdengine, DialectFamilyBase::StreamingCqlFamily, "TDengine"},
    {Dialect::IoTDbTable, DialectFamilyBase::StreamingCqlFamily, "IoTDB Table"},
    {Dialect::Ignite2, DialectFamilyBase::LegacyEnterpriseFamily, "Apache Ignite 2"},
    {Dialect::Ignite3, DialectFamilyBase::LegacyEnterpriseFamily, "Apache Ignite 3"},
    {Dialect::Access, DialectFamilyBase::LegacyEnterpriseFamily, "Microsoft Access"},
    {Dialect::Iris, DialectFamilyBase::LegacyEnterpriseFamily, "InterSystems IRIS"},
    {Dialect::Cache, DialectFamilyBase::LegacyEnterpriseFamily, "InterSystems Cache"},
    {Dialect::HsqlDb, DialectFamilyBase::AnsiSql, "HSQLDB"},
    {Dialect::Derby, DialectFamilyBase::AnsiSql, "Apache Derby"},
    {Dialect::IoTDbTree, DialectFamilyBase::StreamingCqlFamily, "IoTDB Tree"},
    {Dialect::Flink, DialectFamilyBase::StreamingCqlFamily, "Apache Flink SQL"},
    {Dialect::Cassandra, DialectFamilyBase::StreamingCqlFamily, "Apache Cassandra CQL"},
    {Dialect::MonetDb, DialectFamilyBase::OlapFamily, "MonetDB"},
    {Dialect::Ydb, DialectFamilyBase::AnsiSql, "YDB"},
    {Dialect::Drill, DialectFamilyBase::OlapFamily, "Apache Drill"},
    {Dialect::Druid, DialectFamilyBase::OlapFamily, "Apache Druid"},
    {Dialect::Pinot, DialectFamilyBase::OlapFamily, "Apache Pinot"},
    {Dialect::Cubrid, DialectFamilyBase::LegacyEnterpriseFamily, "CUBRID"},
    {Dialect::SqlAnywhere, DialectFamilyBase::TsqlFamily, "SQL Anywhere"},
    {Dialect::KsqlDb, DialectFamilyBase::StreamingCqlFamily, "ksqlDB"},
    {Dialect::Netezza, DialectFamilyBase::OlapFamily, "Netezza"},
    {Dialect::VoltDb, DialectFamilyBase::OlapFamily, "VoltDB"},
    {Dialect::CouchbaseSql, DialectFamilyBase::AnsiSql, "Couchbase SQL++"},
};

static_assert(sizeof(kBuiltinIdentities) / sizeof(kBuiltinIdentities[0]) ==
                  static_cast<std::size_t>(Dialect::Count),
              "kBuiltinIdentities must cover every Dialect enum entry");

DialectCapabilityTraits captureCapabilityTraitsFromSpec(DialectProfile profile,
                                                       const DialectSpec &spec) noexcept {
  DialectCapabilityTraits caps;
  caps.type = detail::computeTypeTraitsFromSpec(spec);
  caps.conversion = detail::computeConversionTraitsFromSpec(spec);
  caps.parser = detail::computeParserTraitsFromSpec(spec);
  caps.lexer = detail::computeLexerTraits(profile);
  caps.syntax = detail::computeSyntaxTraits(profile);
  caps.routine = detail::computeRoutineTraitsFromSpec(spec);
  caps.transaction = detail::computeTransactionTraits(profile);
  caps.temporal = detail::computeTemporalTraitsFromSpec(spec);
  return caps;
}

void populateFromSpec(BuiltinDialectManifest &m, DialectProfile profile,
                      const DialectSpec &spec) {
  const lexical::DialectLexicalFlags lex = lexical::flagsForProfile(profile);

  m.dialect = profile.dialect;
  m.quoteStyle = spec.quoteStyle;
  m.dollarQuoting = lex.dollarQuoting;
  m.nestedComments = lex.nestedComments;
  m.hashComments = lex.hashLineComment;
  m.backslashEscapes = lex.backslashEscapesInSingle;
  m.capabilities = captureCapabilityTraitsFromSpec(profile, spec);
  m.printer = detail::computePrinterTraits(profile);
  m.script = detail::computeScriptTraitsFromSpec(spec);
  m.semantic = detail::computeSemanticTraitsFromSpec(spec);
}

BuiltinDialectManifest buildBuiltinEntry(const BuiltinIdentityEntry &entry) {
  BuiltinDialectManifest m = familyBaseDefaults(entry.family);
  const char *name = dialectName(entry.dialect);
  m.id = name;
  m.displayName = entry.displayName;
  m.family = entry.family;
  m.completionPackKey = name;
  const DialectProfile profile{entry.dialect, SqlExtension::None};
  populateFromSpec(m, profile, buildBuiltinDialectSpec(profile));
  return m;
}

struct OverlayManifestKey {
  Dialect dialect;
  SqlExtension extension;
  std::uintptr_t pluginSpecAddr;

  bool operator==(const OverlayManifestKey &o) const noexcept {
    return dialect == o.dialect && extension == o.extension &&
           pluginSpecAddr == o.pluginSpecAddr;
  }
};

struct OverlayManifestKeyHash {
  std::size_t operator()(const OverlayManifestKey &k) const noexcept {
    std::size_t h = static_cast<std::size_t>(k.dialect) * 1315423911u;
    h ^= static_cast<std::size_t>(k.extension) * 2654435761u;
    h ^= static_cast<std::size_t>(k.pluginSpecAddr) + 0x9e3779b9u + (h << 6) + (h >> 2);
    return h;
  }
};

struct OverlayManifestStore {
  std::mutex mutex;
  std::unordered_map<OverlayManifestKey, std::unique_ptr<const BuiltinDialectManifest>,
                     OverlayManifestKeyHash>
      byKey;
};

OverlayManifestStore &overlayStore() {
  static OverlayManifestStore store;
  return store;
}

struct DerivedManifestStore {
  std::mutex mutex;
  std::unordered_map<std::string, std::shared_ptr<const BuiltinDialectManifest>> byId;
  std::vector<std::shared_ptr<const BuiltinDialectManifest>> retired;
};

DerivedManifestStore &derivedStore() {
  static DerivedManifestStore store;
  return store;
}

#define CHECK_FIELD(label, field)                                                       \
  do {                                                                                 \
    if (exp.field != act.field) {                                                      \
      out.push_back(ManifestAuditMismatch{d, label, formatAuditValue(exp.field),       \
                                           formatAuditValue(act.field)});              \
    }                                                                                  \
  } while (false)

void auditTypeTraits(Dialect d, const DialectTypeTraits &exp, const DialectTypeTraits &act,
    std::vector<ManifestAuditMismatch> &out) {
  CHECK_FIELD("capabilities.type.strictBooleanType", strictBooleanType); CHECK_FIELD("capabilities.type.emptyStringIsNull", emptyStringIsNull); CHECK_FIELD("capabilities.type.concatPropagatesNull", concatPropagatesNull);
  CHECK_FIELD("capabilities.type.sqliteAffinityTyping", sqliteAffinityTyping); CHECK_FIELD("capabilities.type.supportsUnsignedIntegers", supportsUnsignedIntegers); CHECK_FIELD("capabilities.type.supportsTinyIntAsBool", supportsTinyIntAsBool);
  CHECK_FIELD("capabilities.type.tinyIntIsUnsigned", tinyIntIsUnsigned); CHECK_FIELD("capabilities.type.supportsInt248Aliases", supportsInt248Aliases); CHECK_FIELD("capabilities.type.supportsPgSerial", supportsPgSerial);
  CHECK_FIELD("capabilities.type.supportsOracleNumber", supportsOracleNumber); CHECK_FIELD("capabilities.type.supportsMoneyType", supportsMoneyType); CHECK_FIELD("capabilities.type.supportsDecfloat", supportsDecfloat);
  CHECK_FIELD("capabilities.type.bitIsUnsignedOneBitInt", bitIsUnsignedOneBitInt); CHECK_FIELD("capabilities.type.integerDivisionIsFloat", integerDivisionIsFloat); CHECK_FIELD("capabilities.type.resetsDecimalParamsOnCast", resetsDecimalParamsOnCast);
  CHECK_FIELD("capabilities.type.rejectsFloatPrecision", rejectsFloatPrecision); CHECK_FIELD("capabilities.type.acceptsOracleStarPrecision", acceptsOracleStarPrecision); CHECK_FIELD("capabilities.type.supportsOpaqueOracleTinyInt", supportsOpaqueOracleTinyInt);
  CHECK_FIELD("capabilities.type.supportsZeroFillModifier", supportsZeroFillModifier); CHECK_FIELD("capabilities.type.defaultDecimalPrecision", defaultDecimalPrecision); CHECK_FIELD("capabilities.type.maxDecimalPrecision", maxDecimalPrecision);
  CHECK_FIELD("capabilities.type.minDecimalScale", minDecimalScale); CHECK_FIELD("capabilities.type.maxDecimalScale", maxDecimalScale); CHECK_FIELD("capabilities.type.dateIsTimestamp", dateIsTimestamp);
  CHECK_FIELD("capabilities.type.timestampIsRowversion", timestampIsRowversion); CHECK_FIELD("capabilities.type.supportsIntervalType", supportsIntervalType); CHECK_FIELD("capabilities.type.supportsSmallDatetime", supportsSmallDatetime);
  CHECK_FIELD("capabilities.type.usesZeroDefaultTimestampPrecision", usesZeroDefaultTimestampPrecision); CHECK_FIELD("capabilities.type.maxTimestampPrecision", maxTimestampPrecision); CHECK_FIELD("capabilities.type.supportsNvarchar", supportsNvarchar);
  CHECK_FIELD("capabilities.type.supportsVarCharMax", supportsVarCharMax); CHECK_FIELD("capabilities.type.supportsStringTypeAlias", supportsStringTypeAlias); CHECK_FIELD("capabilities.type.supportsTypedArrays", supportsTypedArrays);
  CHECK_FIELD("capabilities.type.usesUtf16CharLength", usesUtf16CharLength); CHECK_FIELD("capabilities.type.charLengthInCharacters", charLengthInCharacters); CHECK_FIELD("capabilities.type.preservesFixedLengthOnCast", preservesFixedLengthOnCast);
  CHECK_FIELD("capabilities.type.maxCharLength", maxCharLength); CHECK_FIELD("capabilities.type.maxVarCharLength", maxVarCharLength); CHECK_FIELD("capabilities.type.maxNCharLength", maxNCharLength);
  CHECK_FIELD("capabilities.type.hasPinotSchemaTypes", hasPinotSchemaTypes); CHECK_FIELD("capabilities.type.hasKsqlDbTypes", hasKsqlDbTypes); CHECK_FIELD("capabilities.type.hasVoltDbTypes", hasVoltDbTypes);
  CHECK_FIELD("capabilities.type.hasYdbTypes", hasYdbTypes); CHECK_FIELD("capabilities.type.hasFirebirdTypeExtensions", hasFirebirdTypeExtensions); CHECK_FIELD("capabilities.type.hasCubridCollections", hasCubridCollections);
  CHECK_FIELD("capabilities.type.hasGoogleSqlTypeSystem", hasGoogleSqlTypeSystem); CHECK_FIELD("capabilities.type.supportsDorisStructExtension", supportsDorisStructExtension); CHECK_FIELD("capabilities.type.hasH2TypeSystem", hasH2TypeSystem);
  CHECK_FIELD("capabilities.type.hasDerbyTypeRules", hasDerbyTypeRules); CHECK_FIELD("capabilities.type.hasAccessTypeRules", hasAccessTypeRules); CHECK_FIELD("capabilities.type.hasTiDbTypeRules", hasTiDbTypeRules);
  CHECK_FIELD("capabilities.type.hasMySqlCoreCastRules", hasMySqlCoreCastRules); CHECK_FIELD("capabilities.type.hasMariaDbTypeSystem", hasMariaDbTypeSystem); CHECK_FIELD("capabilities.type.hasSnowflakeTypeSystem", hasSnowflakeTypeSystem);
  CHECK_FIELD("capabilities.type.hasCassandraTypeRules", hasCassandraTypeRules); CHECK_FIELD("capabilities.type.hasFlinkTimestampTypes", hasFlinkTimestampTypes); CHECK_FIELD("capabilities.type.hasQuestDbTypeSystem", hasQuestDbTypeSystem);
  CHECK_FIELD("capabilities.type.hasIoTDbIntAliases", hasIoTDbIntAliases); CHECK_FIELD("capabilities.type.hasCnosDbBigintAlias", hasCnosDbBigintAlias); CHECK_FIELD("capabilities.type.hasInformixSerialTypes", hasInformixSerialTypes);
  CHECK_FIELD("capabilities.type.hasSapHanaSecondDate", hasSapHanaSecondDate); CHECK_FIELD("capabilities.type.hasPhoenixTypeRules", hasPhoenixTypeRules); CHECK_FIELD("capabilities.type.hasDatabendTypeRules", hasDatabendTypeRules);
  CHECK_FIELD("capabilities.type.hasDremioVariantType", hasDremioVariantType); CHECK_FIELD("capabilities.type.hasDb2Decfloat", hasDb2Decfloat); CHECK_FIELD("capabilities.type.hasTrinoTypeSystem", hasTrinoTypeSystem);
  CHECK_FIELD("capabilities.type.hasSparkSqlTypeSystem", hasSparkSqlTypeSystem); CHECK_FIELD("capabilities.type.hasNetezzaTypeRules", hasNetezzaTypeRules); CHECK_FIELD("capabilities.type.hasHsqlDbTypeRules", hasHsqlDbTypeRules);
  CHECK_FIELD("capabilities.type.hasDrillTypeRules", hasDrillTypeRules); CHECK_FIELD("capabilities.type.hasTdengineKeywordArgs", hasTdengineKeywordArgs); CHECK_FIELD("capabilities.type.hasInfluxDb3Gapfill", hasInfluxDb3Gapfill);
  CHECK_FIELD("capabilities.type.hasTeradataKeywordArgs", hasTeradataKeywordArgs); CHECK_FIELD("capabilities.type.preservesTypedLiteralSqlType", preservesTypedLiteralSqlType); CHECK_FIELD("capabilities.type.allowsEmptyEscapeString", allowsEmptyEscapeString);
  CHECK_FIELD("capabilities.type.usesByteLengthEscape", usesByteLengthEscape); CHECK_FIELD("capabilities.type.supportsMySqlNativeJson", supportsMySqlNativeJson); CHECK_FIELD("capabilities.type.allowsMySqlJsonOps", allowsMySqlJsonOps);
  CHECK_FIELD("capabilities.type.isMySqlOrMariaDb", isMySqlOrMariaDb); CHECK_FIELD("capabilities.type.supportsMySqlWindowArgChecks", supportsMySqlWindowArgChecks); CHECK_FIELD("capabilities.type.requiresPositiveNthValue", requiresPositiveNthValue);
  CHECK_FIELD("capabilities.type.forbidsNullNtile", forbidsNullNtile); CHECK_FIELD("capabilities.type.forbidsNullNthValue", forbidsNullNthValue); CHECK_FIELD("capabilities.type.supportsNvlAndNvl2", supportsNvlAndNvl2);
  CHECK_FIELD("capabilities.type.supportsDynamicNow", supportsDynamicNow); CHECK_FIELD("capabilities.type.hasTypedRowOrStructLiterals", hasTypedRowOrStructLiterals); CHECK_FIELD("capabilities.type.isTimesTenFamily", isTimesTenFamily);
  CHECK_FIELD("capabilities.type.isFireboltFamily", isFireboltFamily);
}

void auditConversionTraits(Dialect d, const DialectConversionTraits &exp, const DialectConversionTraits &act,
    std::vector<ManifestAuditMismatch> &out) {
  CHECK_FIELD("capabilities.conversion.supportsLimitOffset", supportsLimitOffset); CHECK_FIELD("capabilities.conversion.supportsTopClause", supportsTopClause); CHECK_FIELD("capabilities.conversion.supportsFetchFirst", supportsFetchFirst);
  CHECK_FIELD("capabilities.conversion.supportsDualFrom", supportsDualFrom); CHECK_FIELD("capabilities.conversion.supportsIfNull", supportsIfNull); CHECK_FIELD("capabilities.conversion.supportsCoalesce", supportsCoalesce);
  CHECK_FIELD("capabilities.conversion.supportsNvl", supportsNvl); CHECK_FIELD("capabilities.conversion.supportsIsNullFunc", supportsIsNullFunc); CHECK_FIELD("capabilities.conversion.supportsNowFunc", supportsNowFunc);
  CHECK_FIELD("capabilities.conversion.supportsSysdate", supportsSysdate); CHECK_FIELD("capabilities.conversion.supportsLenFunc", supportsLenFunc); CHECK_FIELD("capabilities.conversion.supportsAutoIncrement", supportsAutoIncrement);
  CHECK_FIELD("capabilities.conversion.supportsIdentityColumn", supportsIdentityColumn); CHECK_FIELD("capabilities.conversion.supportsSequenceNextval", supportsSequenceNextval); CHECK_FIELD("capabilities.conversion.supportsSequenceObject", supportsSequenceObject);
  CHECK_FIELD("capabilities.conversion.supportsCreateSequenceIfNotExists", supportsCreateSequenceIfNotExists); CHECK_FIELD("capabilities.conversion.supportsOnConflict", supportsOnConflict); CHECK_FIELD("capabilities.conversion.supportsOnDuplicateKey", supportsOnDuplicateKey);
  CHECK_FIELD("capabilities.conversion.supportsReturning", supportsReturning); CHECK_FIELD("capabilities.conversion.supportsReturningInto", supportsReturningInto); CHECK_FIELD("capabilities.conversion.supportsQualify", supportsQualify);
  CHECK_FIELD("capabilities.conversion.supportsDeleteUsing", supportsDeleteUsing); CHECK_FIELD("capabilities.conversion.supportsDeleteMultiFrom", supportsDeleteMultiFrom); CHECK_FIELD("capabilities.conversion.supportsGenerateSeries", supportsGenerateSeries);
  CHECK_FIELD("capabilities.conversion.supportsValueConstructor", supportsValueConstructor); CHECK_FIELD("capabilities.conversion.supportsBatchGoSeparator", supportsBatchGoSeparator); CHECK_FIELD("capabilities.conversion.supportsSlashBlockTerminator", supportsSlashBlockTerminator);
  CHECK_FIELD("capabilities.conversion.supportsNullSafeEqualOp", supportsNullSafeEqualOp); CHECK_FIELD("capabilities.conversion.supportsDistinctFrom", supportsDistinctFrom); CHECK_FIELD("capabilities.conversion.emptyStringIsNull", emptyStringIsNull);
  CHECK_FIELD("capabilities.conversion.supportsRecursiveWith", supportsRecursiveWith); CHECK_FIELD("capabilities.conversion.supportsSqliteMaintenance", supportsSqliteMaintenance); CHECK_FIELD("capabilities.conversion.nullsSortLastUnconditionally", nullsSortLastUnconditionally);
  CHECK_FIELD("capabilities.conversion.supportsExplicitNullOrderingConversion", supportsExplicitNullOrderingConversion); CHECK_FIELD("capabilities.conversion.supportsGroupingSetsConversion", supportsGroupingSetsConversion); CHECK_FIELD("capabilities.conversion.supportsWindowExclusionConversion", supportsWindowExclusionConversion);
  CHECK_FIELD("capabilities.conversion.blocksUnprovedCrossProductCast", blocksUnprovedCrossProductCast); CHECK_FIELD("capabilities.conversion.supportsSequenceConversion", supportsSequenceConversion); CHECK_FIELD("capabilities.conversion.ascendingNullsFirstHistorical", ascendingNullsFirstHistorical);
  CHECK_FIELD("capabilities.conversion.hasNativeNullSafePredicate", hasNativeNullSafePredicate); CHECK_FIELD("capabilities.conversion.isClickHouseAnalytics", isClickHouseAnalytics); CHECK_FIELD("capabilities.conversion.isDuckDbAnalytics", isDuckDbAnalytics);
  CHECK_FIELD("capabilities.conversion.supportsDateTruncTarget", supportsDateTruncTarget); CHECK_FIELD("capabilities.conversion.supportsMySqlAccountAndReplication", supportsMySqlAccountAndReplication); CHECK_FIELD("capabilities.conversion.supportsMySqlBinlogInspection", supportsMySqlBinlogInspection);
  CHECK_FIELD("capabilities.conversion.supportsMySqlIntersectExceptVersionCheck", supportsMySqlIntersectExceptVersionCheck); CHECK_FIELD("capabilities.conversion.supportsMySqlDelayedTarget", supportsMySqlDelayedTarget); CHECK_FIELD("capabilities.conversion.supportsMySqlNullIfAndCoalesceChecks", supportsMySqlNullIfAndCoalesceChecks);
  CHECK_FIELD("capabilities.conversion.supportsMySqlCharacterConvertNote", supportsMySqlCharacterConvertNote); CHECK_FIELD("capabilities.conversion.supportsMySqlDecimalCaseScaleCheck", supportsMySqlDecimalCaseScaleCheck); CHECK_FIELD("capabilities.conversion.supportsNativeMySqlArrayIndex", supportsNativeMySqlArrayIndex);
  CHECK_FIELD("capabilities.conversion.usesMySqlSignedIntegerCast", usesMySqlSignedIntegerCast); CHECK_FIELD("capabilities.conversion.usesMySqlDefaultVarcharAndDatetime", usesMySqlDefaultVarcharAndDatetime); CHECK_FIELD("capabilities.conversion.supportsMariaDbSequenceSemantics", supportsMariaDbSequenceSemantics);
  CHECK_FIELD("capabilities.conversion.supportsMariaDbEmptyTrimBehavior", supportsMariaDbEmptyTrimBehavior); CHECK_FIELD("capabilities.conversion.supportsTiDbPartialIndexCheck", supportsTiDbPartialIndexCheck); CHECK_FIELD("capabilities.conversion.requiresNativeTrinoExplainAndDdl", requiresNativeTrinoExplainAndDdl);
  CHECK_FIELD("capabilities.conversion.supportsTrinoCrossEngineCheck", supportsTrinoCrossEngineCheck); CHECK_FIELD("capabilities.conversion.supportsH2AtLocalVersionCheck", supportsH2AtLocalVersionCheck); CHECK_FIELD("capabilities.conversion.supportsH2BooleanTarget", supportsH2BooleanTarget);
  CHECK_FIELD("capabilities.conversion.supportsH2TruthTestTarget", supportsH2TruthTestTarget); CHECK_FIELD("capabilities.conversion.supportsDateLiteralTarget", supportsDateLiteralTarget); CHECK_FIELD("capabilities.conversion.supportsCountFilterToCaseTarget", supportsCountFilterToCaseTarget);
  CHECK_FIELD("capabilities.conversion.supportsDistinctOnOrderNullsNote", supportsDistinctOnOrderNullsNote); CHECK_FIELD("capabilities.conversion.supportsOracleCompatPackageDdl", supportsOracleCompatPackageDdl); CHECK_FIELD("capabilities.conversion.appendsSlashAfterPackageSpec", appendsSlashAfterPackageSpec);
  CHECK_FIELD("capabilities.conversion.usesSqlServerLenSemantics", usesSqlServerLenSemantics); CHECK_FIELD("capabilities.conversion.usesYdbAnsiLexerToggle", usesYdbAnsiLexerToggle); CHECK_FIELD("capabilities.conversion.endsPinotRequestBatch", endsPinotRequestBatch);
  CHECK_FIELD("capabilities.conversion.quoteStyle", quoteStyle); CHECK_FIELD("capabilities.conversion.concatOperator", concatOperator); CHECK_FIELD("capabilities.conversion.boolTrueLiteral", boolTrueLiteral);
  CHECK_FIELD("capabilities.conversion.boolFalseLiteral", boolFalseLiteral); CHECK_FIELD("capabilities.conversion.sequenceNoCacheSpelling", sequenceNoCacheSpelling); CHECK_FIELD("capabilities.conversion.maxCoalesceArgs", maxCoalesceArgs);
}

void auditParserTraits(Dialect d, const DialectParserTraits &exp, const DialectParserTraits &act,
    std::vector<ManifestAuditMismatch> &out) {
  CHECK_FIELD("capabilities.parser.supportsDollarQuotes", supportsDollarQuotes); CHECK_FIELD("capabilities.parser.supportsDoubleColonCast", supportsDoubleColonCast); CHECK_FIELD("capabilities.parser.supportsBracketIdent", supportsBracketIdent);
  CHECK_FIELD("capabilities.parser.supportsBacktickIdent", supportsBacktickIdent); CHECK_FIELD("capabilities.parser.supportsPipeConcat", supportsPipeConcat); CHECK_FIELD("capabilities.parser.supportsSpecialIdentChars", supportsSpecialIdentChars);
  CHECK_FIELD("capabilities.parser.allowsEmptyIdentifierName", allowsEmptyIdentifierName); CHECK_FIELD("capabilities.parser.supportsSqliteLooseKeywords", supportsSqliteLooseKeywords); CHECK_FIELD("capabilities.parser.supportsIlike", supportsIlike);
  CHECK_FIELD("capabilities.parser.supportsRegexp", supportsRegexp); CHECK_FIELD("capabilities.parser.supportsRlike", supportsRlike); CHECK_FIELD("capabilities.parser.supportsSimilarTo", supportsSimilarTo);
  CHECK_FIELD("capabilities.parser.supportsGlobOperator", supportsGlobOperator); CHECK_FIELD("capabilities.parser.supportsOracleOuterJoinPlus", supportsOracleOuterJoinPlus); CHECK_FIELD("capabilities.parser.supportsNullSafeEqualOp", supportsNullSafeEqualOp);
  CHECK_FIELD("capabilities.parser.supportsColonAssign", supportsColonAssign); CHECK_FIELD("capabilities.parser.supportsConnectBy", supportsConnectBy); CHECK_FIELD("capabilities.parser.supportsTopPercent", supportsTopPercent);
  CHECK_FIELD("capabilities.parser.supportsTableHints", supportsTableHints); CHECK_FIELD("capabilities.parser.supportsMySqlIndexHints", supportsMySqlIndexHints); CHECK_FIELD("capabilities.parser.supportsAtLocalVars", supportsAtLocalVars);
  CHECK_FIELD("capabilities.parser.supportsHashTempTables", supportsHashTempTables); CHECK_FIELD("capabilities.parser.supportsReturning", supportsReturning); CHECK_FIELD("capabilities.parser.supportsReturningInto", supportsReturningInto);
  CHECK_FIELD("capabilities.parser.supportsSqlServerOutputClause", supportsSqlServerOutputClause); CHECK_FIELD("capabilities.parser.supportsQualifyClause", supportsQualifyClause); CHECK_FIELD("capabilities.parser.supportsPrewhere", supportsPrewhere);
  CHECK_FIELD("capabilities.parser.supportsSettingsClause", supportsSettingsClause); CHECK_FIELD("capabilities.parser.supportsTrailingComma", supportsTrailingComma); CHECK_FIELD("capabilities.parser.supportsArraySubscript", supportsArraySubscript);
  CHECK_FIELD("capabilities.parser.supportsStructLiteral", supportsStructLiteral); CHECK_FIELD("capabilities.parser.supportsAsOnDerivedTable", supportsAsOnDerivedTable); CHECK_FIELD("capabilities.parser.supportsDistinctOn", supportsDistinctOn);
  CHECK_FIELD("capabilities.parser.supportsLateral", supportsLateral); CHECK_FIELD("capabilities.parser.supportsApplyOperator", supportsApplyOperator); CHECK_FIELD("capabilities.parser.supportsBatchGo", supportsBatchGo);
  CHECK_FIELD("capabilities.parser.supportsDualTable", supportsDualTable); CHECK_FIELD("capabilities.parser.supportsRecursiveKeyword", supportsRecursiveKeyword); CHECK_FIELD("capabilities.parser.supportsCteMaterializedHint", supportsCteMaterializedHint);
  CHECK_FIELD("capabilities.parser.supportsOnConflict", supportsOnConflict); CHECK_FIELD("capabilities.parser.supportsOnDuplicateKey", supportsOnDuplicateKey); CHECK_FIELD("capabilities.parser.supportsSqlJsonValueQuery", supportsSqlJsonValueQuery);
  CHECK_FIELD("capabilities.parser.treatsLocalTimeAsIdentInSqlServer", treatsLocalTimeAsIdentInSqlServer); CHECK_FIELD("capabilities.parser.supportsTrinoStarPath", supportsTrinoStarPath); CHECK_FIELD("capabilities.parser.hasCubridParserRules", hasCubridParserRules);
  CHECK_FIELD("capabilities.parser.supportsMySqlOrMariaDbBinary", supportsMySqlOrMariaDbBinary); CHECK_FIELD("capabilities.parser.supportsMySqlOrTiDbOption", supportsMySqlOrTiDbOption); CHECK_FIELD("capabilities.parser.supportsPriorConnectByPrefix", supportsPriorConnectByPrefix);
  CHECK_FIELD("capabilities.parser.hasGoogleSqlParserRules", hasGoogleSqlParserRules); CHECK_FIELD("capabilities.parser.hasSparkSqlSignedLiterals", hasSparkSqlSignedLiterals); CHECK_FIELD("capabilities.parser.hasH2ParserRules", hasH2ParserRules);
  CHECK_FIELD("capabilities.parser.hasHsqlDbParserRules", hasHsqlDbParserRules); CHECK_FIELD("capabilities.parser.hasMariaDbParserRules", hasMariaDbParserRules); CHECK_FIELD("capabilities.parser.hasTiDbParserRules", hasTiDbParserRules);
  CHECK_FIELD("capabilities.parser.hasSnowflakeParserRules", hasSnowflakeParserRules); CHECK_FIELD("capabilities.parser.hasTrinoParserRules", hasTrinoParserRules); CHECK_FIELD("capabilities.parser.hasMonetDbParserRules", hasMonetDbParserRules);
  CHECK_FIELD("capabilities.parser.hasImpalaStringPath", hasImpalaStringPath); CHECK_FIELD("capabilities.parser.hasMySqlCoreOffsetLimit", hasMySqlCoreOffsetLimit); CHECK_FIELD("capabilities.parser.supportsMySqlUnversionedArrayIndex", supportsMySqlUnversionedArrayIndex);
  CHECK_FIELD("capabilities.parser.parsesBooleanKeywordLiterals", parsesBooleanKeywordLiterals); CHECK_FIELD("capabilities.parser.allowsLagLeadThreeArgs", allowsLagLeadThreeArgs); CHECK_FIELD("capabilities.parser.allowsLagLeadUnboundedArgs", allowsLagLeadUnboundedArgs);
  CHECK_FIELD("capabilities.parser.requiresStrictMysqlLikeOrRegExp", requiresStrictMysqlLikeOrRegExp); CHECK_FIELD("capabilities.parser.allowsMySqlDistinctCountCheck", allowsMySqlDistinctCountCheck); CHECK_FIELD("capabilities.parser.allowsNowPrecision", allowsNowPrecision);
  CHECK_FIELD("capabilities.parser.allowsSqliteOrH2BlobLiteral", allowsSqliteOrH2BlobLiteral); CHECK_FIELD("capabilities.parser.allowsFirebirdOrMonetDbHexLiteral", allowsFirebirdOrMonetDbHexLiteral); CHECK_FIELD("capabilities.parser.allowsRowTupleConstructor", allowsRowTupleConstructor);
  CHECK_FIELD("capabilities.parser.allowsBracketArrayConstructor", allowsBracketArrayConstructor); CHECK_FIELD("capabilities.parser.allowsPortableComparisonPredicates", allowsPortableComparisonPredicates); CHECK_FIELD("capabilities.parser.requiresDerivedTableAlias", requiresDerivedTableAlias);
  CHECK_FIELD("capabilities.parser.supportsMatchRecognize", supportsMatchRecognize); CHECK_FIELD("capabilities.parser.allowsUnparenthesizedValuesRow", allowsUnparenthesizedValuesRow); CHECK_FIELD("capabilities.parser.supportsTrailingQualify", supportsTrailingQualify);
  CHECK_FIELD("capabilities.parser.allowsDerivedColumnAliases", allowsDerivedColumnAliases); CHECK_FIELD("capabilities.parser.quotedIdentPreservesCase", quotedIdentPreservesCase); CHECK_FIELD("capabilities.parser.unquotedIdentFoldsUpper", unquotedIdentFoldsUpper);
  CHECK_FIELD("capabilities.parser.unquotedIdentFoldsLower", unquotedIdentFoldsLower); CHECK_FIELD("capabilities.parser.supportsCommaJoinLateral", supportsCommaJoinLateral);
}

void auditLexerTraits(Dialect d, const DialectLexerTraits &exp, const DialectLexerTraits &act,
    std::vector<ManifestAuditMismatch> &out) {
  CHECK_FIELD("capabilities.lexer.isPostgres", isPostgres); CHECK_FIELD("capabilities.lexer.isMySql", isMySql); CHECK_FIELD("capabilities.lexer.isExactMySql", isExactMySql);
  CHECK_FIELD("capabilities.lexer.isNativeMySql", isNativeMySql); CHECK_FIELD("capabilities.lexer.isTiDb", isTiDb); CHECK_FIELD("capabilities.lexer.isOracle", isOracle);
  CHECK_FIELD("capabilities.lexer.isSqlServer", isSqlServer); CHECK_FIELD("capabilities.lexer.isSqlite", isSqlite); CHECK_FIELD("capabilities.lexer.isGoogleSql", isGoogleSql);
  CHECK_FIELD("capabilities.lexer.isSparkSql", isSparkSql); CHECK_FIELD("capabilities.lexer.isFlink", isFlink); CHECK_FIELD("capabilities.lexer.isCassandra", isCassandra);
  CHECK_FIELD("capabilities.lexer.isMonetDb", isMonetDb); CHECK_FIELD("capabilities.lexer.isH2", isH2); CHECK_FIELD("capabilities.lexer.isYdb", isYdb);
  CHECK_FIELD("capabilities.lexer.isDrill", isDrill); CHECK_FIELD("capabilities.lexer.isPinot", isPinot); CHECK_FIELD("capabilities.lexer.isCubrid", isCubrid);
  CHECK_FIELD("capabilities.lexer.isSqlAnywhere", isSqlAnywhere); CHECK_FIELD("capabilities.lexer.isKsqlDb", isKsqlDb); CHECK_FIELD("capabilities.lexer.isNetezza", isNetezza);
  CHECK_FIELD("capabilities.lexer.isVoltDb", isVoltDb); CHECK_FIELD("capabilities.lexer.isCouchbase", isCouchbase); CHECK_FIELD("capabilities.lexer.isSnowflake", isSnowflake);
  CHECK_FIELD("capabilities.lexer.isImpala", isImpala); CHECK_FIELD("capabilities.lexer.isDatabend", isDatabend); CHECK_FIELD("capabilities.lexer.isFirebird", isFirebird);
  CHECK_FIELD("capabilities.lexer.isAccess", isAccess); CHECK_FIELD("capabilities.lexer.isIoTDbTree", isIoTDbTree); CHECK_FIELD("capabilities.lexer.isTrino", isTrino);
  CHECK_FIELD("capabilities.lexer.isDb2", isDb2); CHECK_FIELD("capabilities.lexer.isInformix", isInformix); CHECK_FIELD("capabilities.lexer.isQuestDb", isQuestDb);
  CHECK_FIELD("capabilities.lexer.isTdengine", isTdengine); CHECK_FIELD("capabilities.lexer.isInfluxDb3", isInfluxDb3); CHECK_FIELD("capabilities.lexer.isTeradata", isTeradata);
  CHECK_FIELD("capabilities.lexer.isExasol", isExasol); CHECK_FIELD("capabilities.lexer.isSapHana", isSapHana); CHECK_FIELD("capabilities.lexer.isHsqlDb", isHsqlDb);
  CHECK_FIELD("capabilities.lexer.isVertica", isVertica); CHECK_FIELD("capabilities.lexer.isFireboltFamily", isFireboltFamily); CHECK_FIELD("capabilities.lexer.supportsDollarDigitParam", supportsDollarDigitParam);
  CHECK_FIELD("capabilities.lexer.supportsDollarIdentParam", supportsDollarIdentParam); CHECK_FIELD("capabilities.lexer.supportsQuestionParam", supportsQuestionParam); CHECK_FIELD("capabilities.lexer.supportsHexBlobXQuote", supportsHexBlobXQuote);
  CHECK_FIELD("capabilities.lexer.supportsNumericDurationSuffix", supportsNumericDurationSuffix); CHECK_FIELD("capabilities.lexer.supportsArrowJsonOp", supportsArrowJsonOp); CHECK_FIELD("capabilities.lexer.supportsDoubleArrowJsonOp", supportsDoubleArrowJsonOp);
  CHECK_FIELD("capabilities.lexer.supportsBacktickIdentifier", supportsBacktickIdentifier); CHECK_FIELD("capabilities.lexer.supportsBracketIdentifier", supportsBracketIdentifier); CHECK_FIELD("capabilities.lexer.supportsDoubleQuoteIdentByDefault", supportsDoubleQuoteIdentByDefault);
  CHECK_FIELD("capabilities.lexer.supportsColonParameter", supportsColonParameter); CHECK_FIELD("capabilities.lexer.supportsAlternativeQuote", supportsAlternativeQuote); CHECK_FIELD("capabilities.lexer.supportsAtSymbolToken", supportsAtSymbolToken);
  CHECK_FIELD("capabilities.lexer.supportsBracketOperatorTokens", supportsBracketOperatorTokens); CHECK_FIELD("capabilities.lexer.supportsEscapeFormFeedAndUnicode", supportsEscapeFormFeedAndUnicode);
}

void auditSyntaxTraits(Dialect d, const DialectParserSyntaxTraits &exp, const DialectParserSyntaxTraits &act,
    std::vector<ManifestAuditMismatch> &out) {
  CHECK_FIELD("capabilities.syntax.isPostgres", isPostgres); CHECK_FIELD("capabilities.syntax.isMySql", isMySql); CHECK_FIELD("capabilities.syntax.isExactMySql", isExactMySql);
  CHECK_FIELD("capabilities.syntax.isMariaDb", isMariaDb); CHECK_FIELD("capabilities.syntax.isTiDb", isTiDb); CHECK_FIELD("capabilities.syntax.isOceanBase", isOceanBase);
  CHECK_FIELD("capabilities.syntax.isOracle", isOracle); CHECK_FIELD("capabilities.syntax.isSqlServer", isSqlServer); CHECK_FIELD("capabilities.syntax.isSqlite", isSqlite);
  CHECK_FIELD("capabilities.syntax.isH2", isH2); CHECK_FIELD("capabilities.syntax.isHsqlDb", isHsqlDb); CHECK_FIELD("capabilities.syntax.isDb2", isDb2);
  CHECK_FIELD("capabilities.syntax.isDerby", isDerby); CHECK_FIELD("capabilities.syntax.isFirebird", isFirebird); CHECK_FIELD("capabilities.syntax.isTrino", isTrino);
  CHECK_FIELD("capabilities.syntax.isGoogleSql", isGoogleSql); CHECK_FIELD("capabilities.syntax.isFlink", isFlink); CHECK_FIELD("capabilities.syntax.isCassandra", isCassandra);
  CHECK_FIELD("capabilities.syntax.isCubrid", isCubrid); CHECK_FIELD("capabilities.syntax.isImpala", isImpala); CHECK_FIELD("capabilities.syntax.isDatabend", isDatabend);
  CHECK_FIELD("capabilities.syntax.isAccess", isAccess); CHECK_FIELD("capabilities.syntax.isSapHana", isSapHana); CHECK_FIELD("capabilities.syntax.isTdengine", isTdengine);
  CHECK_FIELD("capabilities.syntax.isCnosDb", isCnosDb); CHECK_FIELD("capabilities.syntax.isIoTDbTable", isIoTDbTable); CHECK_FIELD("capabilities.syntax.isNetezza", isNetezza);
  CHECK_FIELD("capabilities.syntax.isNativePostgres", isNativePostgres); CHECK_FIELD("capabilities.syntax.isCorePostgres", isCorePostgres); CHECK_FIELD("capabilities.syntax.isNativeMySql", isNativeMySql);
  CHECK_FIELD("capabilities.syntax.isNativeOracle", isNativeOracle); CHECK_FIELD("capabilities.syntax.isNativeSqlServer", isNativeSqlServer); CHECK_FIELD("capabilities.syntax.isMySqlOrMariaDb", isMySqlOrMariaDb);
  CHECK_FIELD("capabilities.syntax.isCoreMySqlOrMariaDb", isCoreMySqlOrMariaDb); CHECK_FIELD("capabilities.syntax.isOracleNonDameng", isOracleNonDameng); CHECK_FIELD("capabilities.syntax.supportsWithRecursive", supportsWithRecursive);
  CHECK_FIELD("capabilities.syntax.supportsCteMaterialized", supportsCteMaterialized); CHECK_FIELD("capabilities.syntax.supportsPositionedCurrentOf", supportsPositionedCurrentOf); CHECK_FIELD("capabilities.syntax.supportsNamedWindows", supportsNamedWindows);
  CHECK_FIELD("capabilities.syntax.supportsWindowExclude", supportsWindowExclude); CHECK_FIELD("capabilities.syntax.supportsWindowFilter", supportsWindowFilter); CHECK_FIELD("capabilities.syntax.supportsTableQuery", supportsTableQuery);
  CHECK_FIELD("capabilities.syntax.supportsValuesQuery", supportsValuesQuery); CHECK_FIELD("capabilities.syntax.supportsInsertConflictTargets", supportsInsertConflictTargets); CHECK_FIELD("capabilities.syntax.supportsPostgresDropDatabase", supportsPostgresDropDatabase);
  CHECK_FIELD("capabilities.syntax.supportsTimeZoneTypeModifier", supportsTimeZoneTypeModifier); CHECK_FIELD("capabilities.syntax.allowsMinusOperator", allowsMinusOperator); CHECK_FIELD("capabilities.syntax.supportsSetOperandParens", supportsSetOperandParens);
}

void auditRoutineTraits(Dialect d, const DialectRoutineTraits &exp, const DialectRoutineTraits &act,
    std::vector<ManifestAuditMismatch> &out) {
  CHECK_FIELD("capabilities.routine.isOracleEngine", isOracleEngine); CHECK_FIELD("capabilities.routine.isPostgresEngine", isPostgresEngine); CHECK_FIELD("capabilities.routine.isSqlServerEngine", isSqlServerEngine);
  CHECK_FIELD("capabilities.routine.isMySqlEngine", isMySqlEngine); CHECK_FIELD("capabilities.routine.isMySqlFamilyEngine", isMySqlFamilyEngine); CHECK_FIELD("capabilities.routine.isMariaDbEngine", isMariaDbEngine);
  CHECK_FIELD("capabilities.routine.isFirebirdEngine", isFirebirdEngine); CHECK_FIELD("capabilities.routine.isTiDbEngine", isTiDbEngine); CHECK_FIELD("capabilities.routine.isSqliteEngine", isSqliteEngine);
  CHECK_FIELD("capabilities.routine.isMySqlEventDialect", isMySqlEventDialect); CHECK_FIELD("capabilities.routine.allowsMySqlRoutineScope", allowsMySqlRoutineScope); CHECK_FIELD("capabilities.routine.usesSecurityDefinerDefault", usesSecurityDefinerDefault);
  CHECK_FIELD("capabilities.routine.rejectsStoredRoutines", rejectsStoredRoutines); CHECK_FIELD("capabilities.routine.supportsOracleCompatPackage", supportsOracleCompatPackage); CHECK_FIELD("capabilities.routine.supportsPostgresAnonymousBlock", supportsPostgresAnonymousBlock);
  CHECK_FIELD("capabilities.routine.supportsOracleExistenceGuard", supportsOracleExistenceGuard); CHECK_FIELD("capabilities.routine.supportsCreateIfNotExists", supportsCreateIfNotExists); CHECK_FIELD("capabilities.routine.supportsStackedDiagnostics", supportsStackedDiagnostics);
  CHECK_FIELD("capabilities.routine.supportsMySqlReplicaKeyword", supportsMySqlReplicaKeyword); CHECK_FIELD("capabilities.routine.supportsMySqlDefaultInSet", supportsMySqlDefaultInSet); CHECK_FIELD("capabilities.routine.supportsFirebirdExecuteBlock", supportsFirebirdExecuteBlock);
  CHECK_FIELD("capabilities.routine.supportsPostgresBareReturn", supportsPostgresBareReturn); CHECK_FIELD("capabilities.routine.supportsPostgresExternalRoutine", supportsPostgresExternalRoutine); CHECK_FIELD("capabilities.routine.supportsPostgresCorpusAttributes", supportsPostgresCorpusAttributes);
  CHECK_FIELD("capabilities.routine.usesDialectDdlFunctions", usesDialectDdlFunctions); CHECK_FIELD("capabilities.routine.isExactMySqlProfile", isExactMySqlProfile); CHECK_FIELD("capabilities.routine.isExactPostgresProfile", isExactPostgresProfile);
  CHECK_FIELD("capabilities.routine.isExactOracleProfile", isExactOracleProfile);
}

void auditTransactionTraits(Dialect d, const DialectTransactionTraits &exp, const DialectTransactionTraits &act,
    std::vector<ManifestAuditMismatch> &out) {
  CHECK_FIELD("capabilities.transaction.usesSimplifiedBeginCommitRollback", usesSimplifiedBeginCommitRollback); CHECK_FIELD("capabilities.transaction.usesSqlServerTransactions", usesSqlServerTransactions); CHECK_FIELD("capabilities.transaction.usesPostgresTransactions", usesPostgresTransactions);
  CHECK_FIELD("capabilities.transaction.usesSqliteTransactions", usesSqliteTransactions); CHECK_FIELD("capabilities.transaction.supportsTiDbSetTransactionProbe", supportsTiDbSetTransactionProbe); CHECK_FIELD("capabilities.transaction.supportsOracleSetTransaction", supportsOracleSetTransaction);
  CHECK_FIELD("capabilities.transaction.supportsInformixBegin", supportsInformixBegin); CHECK_FIELD("capabilities.transaction.supportsMonetDbTransactions", supportsMonetDbTransactions); CHECK_FIELD("capabilities.transaction.supportsNetezzaBegin", supportsNetezzaBegin);
  CHECK_FIELD("capabilities.transaction.supportsH2Transactions", supportsH2Transactions); CHECK_FIELD("capabilities.transaction.tracksTransactionScriptState", tracksTransactionScriptState); CHECK_FIELD("capabilities.transaction.clearsDeclarationsOnMySqlRollback", clearsDeclarationsOnMySqlRollback);
  CHECK_FIELD("capabilities.transaction.rejectsNestedBegin", rejectsNestedBegin); CHECK_FIELD("capabilities.transaction.preservesStateOnUnmatchedRollback", preservesStateOnUnmatchedRollback); CHECK_FIELD("capabilities.transaction.keepsH2StateOnMissingSavepoint", keepsH2StateOnMissingSavepoint);
  CHECK_FIELD("capabilities.transaction.foldsSavepointNames", foldsSavepointNames); CHECK_FIELD("capabilities.transaction.beginsImplicitlyOnSavepoint", beginsImplicitlyOnSavepoint);
}

void auditTemporalTraits(Dialect d, const DialectTemporalTraits &exp, const DialectTemporalTraits &act,
    std::vector<ManifestAuditMismatch> &out) {
  CHECK_FIELD("capabilities.temporal.isPostgres", isPostgres); CHECK_FIELD("capabilities.temporal.isOracle", isOracle); CHECK_FIELD("capabilities.temporal.isH2", isH2);
  CHECK_FIELD("capabilities.temporal.isTrino", isTrino); CHECK_FIELD("capabilities.temporal.isHsqlDb", isHsqlDb); CHECK_FIELD("capabilities.temporal.isFlink", isFlink);
  CHECK_FIELD("capabilities.temporal.isVertica", isVertica); CHECK_FIELD("capabilities.temporal.isNetezza", isNetezza); CHECK_FIELD("capabilities.temporal.isMonetDb", isMonetDb);
  CHECK_FIELD("capabilities.temporal.isFirebird", isFirebird); CHECK_FIELD("capabilities.temporal.supportsStandardIntervalSpec", supportsStandardIntervalSpec); CHECK_FIELD("capabilities.temporal.requiresIntervalLeadingField", requiresIntervalLeadingField);
  CHECK_FIELD("capabilities.temporal.allowsQuotedExtractField", allowsQuotedExtractField);
}

void auditPrinterTraits(Dialect d, const DialectPrinterTraits &exp, const DialectPrinterTraits &act,
    std::vector<ManifestAuditMismatch> &out) {
  CHECK_FIELD("printer.isPostgresEngine", isPostgresEngine); CHECK_FIELD("printer.isMySqlEngine", isMySqlEngine); CHECK_FIELD("printer.isMariaDbEngine", isMariaDbEngine);
  CHECK_FIELD("printer.isOracleEngine", isOracleEngine); CHECK_FIELD("printer.isSqlServerEngine", isSqlServerEngine); CHECK_FIELD("printer.isH2Engine", isH2Engine);
  CHECK_FIELD("printer.isSparkSqlEngine", isSparkSqlEngine); CHECK_FIELD("printer.isTrinoEngine", isTrinoEngine); CHECK_FIELD("printer.isExactPostgresProfile", isExactPostgresProfile);
  CHECK_FIELD("printer.isExactMySqlProfile", isExactMySqlProfile); CHECK_FIELD("printer.isExactMariaDbProfile", isExactMariaDbProfile); CHECK_FIELD("printer.isExactOracleProfile", isExactOracleProfile);
  CHECK_FIELD("printer.isExactSqlServerProfile", isExactSqlServerProfile); CHECK_FIELD("printer.isMySqlOrMariaDbEngine", isMySqlOrMariaDbEngine); CHECK_FIELD("printer.isMySqlFamilyEngine", isMySqlFamilyEngine);
  CHECK_FIELD("printer.isSqliteEngine", isSqliteEngine); CHECK_FIELD("printer.isDb2Engine", isDb2Engine); CHECK_FIELD("printer.isFirebirdEngine", isFirebirdEngine);
  CHECK_FIELD("printer.isTiDbEngine", isTiDbEngine); CHECK_FIELD("printer.isOceanBaseEngine", isOceanBaseEngine); CHECK_FIELD("printer.isCnosDbEngine", isCnosDbEngine);
  CHECK_FIELD("printer.isCubridEngine", isCubridEngine); CHECK_FIELD("printer.isDerbyEngine", isDerbyEngine); CHECK_FIELD("printer.isExasolEngine", isExasolEngine);
  CHECK_FIELD("printer.isHsqlDbEngine", isHsqlDbEngine); CHECK_FIELD("printer.isInformixEngine", isInformixEngine); CHECK_FIELD("printer.isMonetDbEngine", isMonetDbEngine);
  CHECK_FIELD("printer.isQuestDbEngine", isQuestDbEngine); CHECK_FIELD("printer.isTeradataEngine", isTeradataEngine); CHECK_FIELD("printer.supportsWindowExcludeClause", supportsWindowExcludeClause);
  CHECK_FIELD("printer.supportsNativeNamedWindows", supportsNativeNamedWindows); CHECK_FIELD("printer.supportsLockingReadTarget", supportsLockingReadTarget); CHECK_FIELD("printer.supportsMySqlPartitionSelection", supportsMySqlPartitionSelection);
  CHECK_FIELD("printer.supportsNativeTopPercent", supportsNativeTopPercent); CHECK_FIELD("printer.supportsRecursiveCteSearchCycle", supportsRecursiveCteSearchCycle); CHECK_FIELD("printer.supportsCteMaterializedTarget", supportsCteMaterializedTarget);
  CHECK_FIELD("printer.supportsUseSchemaCommand", supportsUseSchemaCommand); CHECK_FIELD("printer.supportsUseDatabaseCommand", supportsUseDatabaseCommand); CHECK_FIELD("printer.supportsMySqlOrMariaDb", supportsMySqlOrMariaDb);
  CHECK_FIELD("printer.supportsMySqlOrTiDb", supportsMySqlOrTiDb); CHECK_FIELD("printer.supportsMySqlDiagnosticOptions", supportsMySqlDiagnosticOptions); CHECK_FIELD("printer.supportsIdentityOverrideSyntax", supportsIdentityOverrideSyntax);
  CHECK_FIELD("printer.supportsNativeMinusSetOp", supportsNativeMinusSetOp); CHECK_FIELD("printer.supportsNativeRowValueConstructor", supportsNativeRowValueConstructor); CHECK_FIELD("printer.supportsValuesQueryTarget", supportsValuesQueryTarget);
  CHECK_FIELD("printer.supportsTableValuesTarget", supportsTableValuesTarget); CHECK_FIELD("printer.supportsBeginTransactionWord", supportsBeginTransactionWord); CHECK_FIELD("printer.supportsNativeSnapshotIsolation", supportsNativeSnapshotIsolation);
  CHECK_FIELD("printer.supportsDerivedTableAliasRequired", supportsDerivedTableAliasRequired); CHECK_FIELD("printer.supportsNativeUnnestTypeSyntax", supportsNativeUnnestTypeSyntax); CHECK_FIELD("printer.supportsNativeFirebirdProcedure", supportsNativeFirebirdProcedure);
  CHECK_FIELD("printer.supportsNativeExasolSkyline", supportsNativeExasolSkyline); CHECK_FIELD("printer.supportsNativeDerbyTrigger", supportsNativeDerbyTrigger); CHECK_FIELD("printer.supportsNativeHsqlDbPeriod", supportsNativeHsqlDbPeriod);
  CHECK_FIELD("printer.supportsFirebirdArrayBounds", supportsFirebirdArrayBounds); CHECK_FIELD("printer.supportsH2ArrayCardinalities", supportsH2ArrayCardinalities); CHECK_FIELD("printer.supportsSignedNumericModifier", supportsSignedNumericModifier);
  CHECK_FIELD("printer.supportsPersistentGeneratedColumn", supportsPersistentGeneratedColumn); CHECK_FIELD("printer.supportsOceanBaseIndexScope", supportsOceanBaseIndexScope); CHECK_FIELD("printer.supportsOceanBaseTableOptions", supportsOceanBaseTableOptions);
  CHECK_FIELD("printer.supportsTiDbAutoRandom", supportsTiDbAutoRandom); CHECK_FIELD("printer.supportsTiDbTtlOptions", supportsTiDbTtlOptions); CHECK_FIELD("printer.supportsTiDbIndexAdvisor", supportsTiDbIndexAdvisor);
  CHECK_FIELD("printer.supportsTiDbRecovery", supportsTiDbRecovery); CHECK_FIELD("printer.supportsTiDbAdminShowDdl", supportsTiDbAdminShowDdl); CHECK_FIELD("printer.supportsCubridDdlSyntax", supportsCubridDdlSyntax);
  CHECK_FIELD("printer.supportsMySqlDdlPartition", supportsMySqlDdlPartition); CHECK_FIELD("printer.supportsIntervalTarget", supportsIntervalTarget); CHECK_FIELD("printer.supportsTypedCastSyntax", supportsTypedCastSyntax);
  CHECK_FIELD("printer.supportsMySqlHexByteLiteral", supportsMySqlHexByteLiteral); CHECK_FIELD("printer.supportsNativeRowTupleExpr", supportsNativeRowTupleExpr); CHECK_FIELD("printer.supportsNativeArrayLiteral", supportsNativeArrayLiteral);
  CHECK_FIELD("printer.supportsFirebirdHexOrError", supportsFirebirdHexOrError); CHECK_FIELD("printer.supportsHsqlDbTemporalUnary", supportsHsqlDbTemporalUnary); CHECK_FIELD("printer.supportsNativeIntervalType", supportsNativeIntervalType);
  CHECK_FIELD("printer.formatsExasolPreferenceClause", formatsExasolPreferenceClause); CHECK_FIELD("printer.formatsTeradataSampleClause", formatsTeradataSampleClause); CHECK_FIELD("printer.formatsQuestDbJoinKeywords", formatsQuestDbJoinKeywords);
  CHECK_FIELD("printer.formatsInformixSessionSyntax", formatsInformixSessionSyntax); CHECK_FIELD("printer.formatsMonetDbKeywords", formatsMonetDbKeywords); CHECK_FIELD("printer.formatsCnosDbKeywords", formatsCnosDbKeywords);
  CHECK_FIELD("printer.formatsHierarchyKeywords", formatsHierarchyKeywords); CHECK_FIELD("printer.formatsFirebirdRoutineSyntax", formatsFirebirdRoutineSyntax); CHECK_FIELD("printer.formatsOracleRoutineSyntax", formatsOracleRoutineSyntax);
  CHECK_FIELD("printer.formatsSqlServerBatchGo", formatsSqlServerBatchGo); CHECK_FIELD("printer.formatsOracleSlashTerminator", formatsOracleSlashTerminator); CHECK_FIELD("printer.formatsPostgresRoutineBodies", formatsPostgresRoutineBodies);
  CHECK_FIELD("printer.formatsPostgresColonSyntax", formatsPostgresColonSyntax); CHECK_FIELD("printer.formatsSparkColonParam", formatsSparkColonParam); CHECK_FIELD("printer.formatsReplaceStatement", formatsReplaceStatement);
  CHECK_FIELD("printer.formatsSqlServerApplyJoin", formatsSqlServerApplyJoin); CHECK_FIELD("printer.formatsSqlServerOutputClause", formatsSqlServerOutputClause); CHECK_FIELD("printer.formatsH2MergeReturning", formatsH2MergeReturning);
  CHECK_FIELD("printer.formatsDb2MergeElseIgnore", formatsDb2MergeElseIgnore); CHECK_FIELD("printer.formatsTrinoPrepareHeader", formatsTrinoPrepareHeader);
}

void auditScriptTraits(Dialect d, const DialectScriptTraits &exp, const DialectScriptTraits &act,
    std::vector<ManifestAuditMismatch> &out) {
  CHECK_FIELD("script.isPostgres", isPostgres); CHECK_FIELD("script.isMySql", isMySql); CHECK_FIELD("script.isMariaDb", isMariaDb);
  CHECK_FIELD("script.isTiDb", isTiDb); CHECK_FIELD("script.isOracle", isOracle); CHECK_FIELD("script.isSqlServer", isSqlServer);
  CHECK_FIELD("script.isSqlite", isSqlite); CHECK_FIELD("script.isSqlAnywhere", isSqlAnywhere); CHECK_FIELD("script.isCassandra", isCassandra);
  CHECK_FIELD("script.isDrill", isDrill); CHECK_FIELD("script.isDb2", isDb2); CHECK_FIELD("script.isInformix", isInformix);
  CHECK_FIELD("script.isDerby", isDerby); CHECK_FIELD("script.isPinot", isPinot); CHECK_FIELD("script.isTrino", isTrino);
  CHECK_FIELD("script.isFirebird", isFirebird); CHECK_FIELD("script.isIoTDbTree", isIoTDbTree); CHECK_FIELD("script.isH2", isH2);
  CHECK_FIELD("script.isHsqlDb", isHsqlDb); CHECK_FIELD("script.isCubrid", isCubrid); CHECK_FIELD("script.isCouchbaseSql", isCouchbaseSql);
  CHECK_FIELD("script.isDruid", isDruid); CHECK_FIELD("script.isKsqlDb", isKsqlDb); CHECK_FIELD("script.isNetezza", isNetezza);
  CHECK_FIELD("script.isSnowflake", isSnowflake); CHECK_FIELD("script.isYdb", isYdb); CHECK_FIELD("script.isCnosDb", isCnosDb);
  CHECK_FIELD("script.isMonetDb", isMonetDb); CHECK_FIELD("script.isVertica", isVertica); CHECK_FIELD("script.isTdengine", isTdengine);
  CHECK_FIELD("script.isQuestDb", isQuestDb); CHECK_FIELD("script.isTeradata", isTeradata); CHECK_FIELD("script.isGoogleSql", isGoogleSql);
  CHECK_FIELD("script.isFireboltFamily", isFireboltFamily); CHECK_FIELD("script.isTimesTenFamily", isTimesTenFamily); CHECK_FIELD("script.forcesCaseSensitiveIdentifiers", forcesCaseSensitiveIdentifiers);
  CHECK_FIELD("script.tracksOverlayNamespaceSelection", tracksOverlayNamespaceSelection); CHECK_FIELD("script.usesBaseCatalogWhenRelationsEmpty", usesBaseCatalogWhenRelationsEmpty); CHECK_FIELD("script.tracksExplicitTransactionState", tracksExplicitTransactionState);
  CHECK_FIELD("script.preservesStateOnUnmatchedRollback", preservesStateOnUnmatchedRollback); CHECK_FIELD("script.usesMySqlRollbackDeclarationClear", usesMySqlRollbackDeclarationClear); CHECK_FIELD("script.foldsSavepointNames", foldsSavepointNames);
  CHECK_FIELD("script.keepsH2StateOnMissingSavepoint", keepsH2StateOnMissingSavepoint); CHECK_FIELD("script.usesGoBatchSeparator", usesGoBatchSeparator); CHECK_FIELD("script.usesOracleSlashSeparator", usesOracleSlashSeparator);
  CHECK_FIELD("script.usesFirebirdSetTerm", usesFirebirdSetTerm); CHECK_FIELD("script.usesClientLineEnd", usesClientLineEnd); CHECK_FIELD("script.supportsPostgresPackageScript", supportsPostgresPackageScript);
  CHECK_FIELD("script.supportsOracleTriggerScript", supportsOracleTriggerScript); CHECK_FIELD("script.recordsOracleReturningModifiers", recordsOracleReturningModifiers);
}

void auditSemanticTraits(Dialect d, const DialectSemanticTraits &exp, const DialectSemanticTraits &act,
    std::vector<ManifestAuditMismatch> &out) {
  CHECK_FIELD("semantic.isPostgres", isPostgres); CHECK_FIELD("semantic.isMySql", isMySql); CHECK_FIELD("semantic.isMariaDb", isMariaDb);
  CHECK_FIELD("semantic.isTiDb", isTiDb); CHECK_FIELD("semantic.isOceanBase", isOceanBase); CHECK_FIELD("semantic.isOracle", isOracle);
  CHECK_FIELD("semantic.isSqlServer", isSqlServer); CHECK_FIELD("semantic.isSqlite", isSqlite); CHECK_FIELD("semantic.isDb2", isDb2);
  CHECK_FIELD("semantic.isDerby", isDerby); CHECK_FIELD("semantic.isH2", isH2); CHECK_FIELD("semantic.isHsqlDb", isHsqlDb);
  CHECK_FIELD("semantic.isFirebird", isFirebird); CHECK_FIELD("semantic.isTrino", isTrino); CHECK_FIELD("semantic.isSnowflake", isSnowflake);
  CHECK_FIELD("semantic.isGoogleSql", isGoogleSql); CHECK_FIELD("semantic.isSparkSql", isSparkSql); CHECK_FIELD("semantic.isFlink", isFlink);
  CHECK_FIELD("semantic.isCassandra", isCassandra); CHECK_FIELD("semantic.isCouchbaseSql", isCouchbaseSql); CHECK_FIELD("semantic.isCubrid", isCubrid);
  CHECK_FIELD("semantic.isSqlAnywhere", isSqlAnywhere); CHECK_FIELD("semantic.isKsqlDb", isKsqlDb); CHECK_FIELD("semantic.isNetezza", isNetezza);
  CHECK_FIELD("semantic.isVoltDb", isVoltDb); CHECK_FIELD("semantic.isPinot", isPinot); CHECK_FIELD("semantic.isIoTDbTree", isIoTDbTree);
  CHECK_FIELD("semantic.isIoTDbTable", isIoTDbTable); CHECK_FIELD("semantic.isTdengine", isTdengine); CHECK_FIELD("semantic.isInfluxDb3", isInfluxDb3);
  CHECK_FIELD("semantic.isQuestDb", isQuestDb); CHECK_FIELD("semantic.isTeradata", isTeradata); CHECK_FIELD("semantic.isExasol", isExasol);
  CHECK_FIELD("semantic.isMonetDb", isMonetDb); CHECK_FIELD("semantic.isInformix", isInformix); CHECK_FIELD("semantic.isDruid", isDruid);
  CHECK_FIELD("semantic.isDrill", isDrill); CHECK_FIELD("semantic.isDremio", isDremio); CHECK_FIELD("semantic.isDatabend", isDatabend);
  CHECK_FIELD("semantic.isImpala", isImpala); CHECK_FIELD("semantic.isPhoenix", isPhoenix); CHECK_FIELD("semantic.isVertica", isVertica);
  CHECK_FIELD("semantic.isYdb", isYdb); CHECK_FIELD("semantic.isSapHana", isSapHana); CHECK_FIELD("semantic.isCnosDb", isCnosDb);
  CHECK_FIELD("semantic.isIgnite2", isIgnite2); CHECK_FIELD("semantic.isAccess", isAccess); CHECK_FIELD("semantic.isNativePostgres", isNativePostgres);
  CHECK_FIELD("semantic.isNativeMySql", isNativeMySql); CHECK_FIELD("semantic.isNativeOracle", isNativeOracle); CHECK_FIELD("semantic.isNativeSqlServer", isNativeSqlServer);
  CHECK_FIELD("semantic.isNativeDb2", isNativeDb2); CHECK_FIELD("semantic.isNativeTrino", isNativeTrino); CHECK_FIELD("semantic.isMySqlOrMariaDb", isMySqlOrMariaDb);
  CHECK_FIELD("semantic.isMySqlFamily", isMySqlFamily); CHECK_FIELD("semantic.isPostgresFamily", isPostgresFamily); CHECK_FIELD("semantic.isSqlServerFamily", isSqlServerFamily);
  CHECK_FIELD("semantic.isGreenplumExt", isGreenplumExt); CHECK_FIELD("semantic.isFireboltExt", isFireboltExt); CHECK_FIELD("semantic.isTimesTenExt", isTimesTenExt);
  CHECK_FIELD("semantic.isNativeMariaDb", isNativeMariaDb); CHECK_FIELD("semantic.isPostgresOrDb2", isPostgresOrDb2); CHECK_FIELD("semantic.isTiDbOrOceanBase", isTiDbOrOceanBase);
  CHECK_FIELD("semantic.isSqlServerOrOracle", isSqlServerOrOracle); CHECK_FIELD("semantic.isOracleOrPostgres", isOracleOrPostgres); CHECK_FIELD("semantic.isDrillOrDruid", isDrillOrDruid);
  CHECK_FIELD("semantic.validatesWarehouseQualify", validatesWarehouseQualify); CHECK_FIELD("semantic.validatesHierarchy", validatesHierarchy); CHECK_FIELD("semantic.validatesViewColumnNames", validatesViewColumnNames);
  CHECK_FIELD("semantic.usesScriptContextNames", usesScriptContextNames); CHECK_FIELD("semantic.supportsNamedArguments", supportsNamedArguments); CHECK_FIELD("semantic.usesStrictDmlAssignments", usesStrictDmlAssignments);
  CHECK_FIELD("semantic.usesCaseSensitiveCtasKeys", usesCaseSensitiveCtasKeys); CHECK_FIELD("semantic.bindsQualifyInputFirst", bindsQualifyInputFirst); CHECK_FIELD("semantic.allowsExpressionAliases", allowsExpressionAliases);
  CHECK_FIELD("semantic.usesDeclaredColumnMetadata", usesDeclaredColumnMetadata); CHECK_FIELD("semantic.usesActiveProfileForDeclaredColumn", usesActiveProfileForDeclaredColumn); CHECK_FIELD("semantic.usesPostgresOrderAliasRules", usesPostgresOrderAliasRules);
}

#undef CHECK_FIELD

void checkBool(Dialect d, const char *dim, bool exp, bool act,
               std::vector<ManifestAuditMismatch> &out) {
  if (exp != act) {
    out.push_back(ManifestAuditMismatch{d, dim, formatAuditValue(exp), formatAuditValue(act)});
  }
}

void checkQuote(Dialect d, const char *dim, IdentifierQuoteStyle exp, IdentifierQuoteStyle act,
                std::vector<ManifestAuditMismatch> &out) {
  if (exp != act) {
    out.push_back(ManifestAuditMismatch{d, dim, formatAuditValue(exp), formatAuditValue(act)});
  }
}

void checkStr(Dialect d, const char *dim, std::string_view exp, std::string_view act,
              std::vector<ManifestAuditMismatch> &out) {
  if (exp != act) {
    out.push_back(ManifestAuditMismatch{d, dim, std::string(exp), std::string(act)});
  }
}

} // namespace

const char *dialectFamilyBaseName(DialectFamilyBase family) noexcept {
  switch (family) {
  case DialectFamilyBase::AnsiSql: return "ansi-sql";
  case DialectFamilyBase::MySqlFamily: return "mysql-family";
  case DialectFamilyBase::PostgresFamily: return "postgres-family";
  case DialectFamilyBase::OracleFamily: return "oracle-family";
  case DialectFamilyBase::TsqlFamily: return "tsql-family";
  case DialectFamilyBase::SqliteFamily: return "sqlite-family";
  case DialectFamilyBase::OlapFamily: return "olap-family";
  case DialectFamilyBase::StreamingCqlFamily: return "streaming-cql-family";
  case DialectFamilyBase::LegacyEnterpriseFamily: return "legacy-enterprise-family";
  }
  return "ansi-sql";
}

BuiltinDialectManifest familyBaseDefaults(DialectFamilyBase family) {
  BuiltinDialectManifest m;
  const Dialect ref = referenceDialectForFamily(family);
  const DialectProfile profile{ref, SqlExtension::None};
  m.family = family;
  m.id = dialectFamilyBaseName(family);
  m.displayName = dialectFamilyBaseName(family);
  m.completionPackKey = dialectName(ref);
  populateFromSpec(m, profile, buildBuiltinDialectSpec(profile));
  return m;
}

BuiltinDialectManifest applyManifestDelta(BuiltinDialectManifest base,
                                          const BuiltinDialectDelta &delta) {
  if (delta.dialect.has_value()) base.dialect = *delta.dialect;
  if (delta.id.has_value()) base.id = *delta.id;
  if (delta.displayName.has_value()) base.displayName = *delta.displayName;
  if (delta.family.has_value()) base.family = *delta.family;
  if (delta.completionPackKey.has_value()) base.completionPackKey = *delta.completionPackKey;

  if (delta.quoteStyle.has_value()) base.quoteStyle = *delta.quoteStyle;
  if (delta.dollarQuoting.has_value()) base.dollarQuoting = *delta.dollarQuoting;
  if (delta.nestedComments.has_value()) base.nestedComments = *delta.nestedComments;
  if (delta.hashComments.has_value()) base.hashComments = *delta.hashComments;
  if (delta.backslashEscapes.has_value()) base.backslashEscapes = *delta.backslashEscapes;

  if (delta.capabilities.has_value()) base.capabilities = *delta.capabilities;
  if (delta.printer.has_value()) base.printer = *delta.printer;
  if (delta.script.has_value()) base.script = *delta.script;
  if (delta.semantic.has_value()) base.semantic = *delta.semantic;

  if (delta.supportsCtes.has_value()) {
    base.capabilityOverrides.supportsCtes = *delta.supportsCtes;
    base.capabilities.conversion.supportsRecursiveWith = *delta.supportsCtes;
    base.capabilities.parser.supportsRecursiveKeyword = *delta.supportsCtes;
  }
  if (delta.supportsWindowFunctions.has_value()) {
    base.capabilityOverrides.supportsWindowFunctions = *delta.supportsWindowFunctions;
  }
  if (delta.supportsReturning.has_value()) {
    base.capabilityOverrides.supportsReturning = *delta.supportsReturning;
    base.capabilities.conversion.supportsReturning = *delta.supportsReturning;
    base.capabilities.parser.supportsReturning = *delta.supportsReturning;
  }
  if (delta.supportsGroupingSets.has_value()) {
    base.capabilityOverrides.supportsGroupingSets = *delta.supportsGroupingSets;
    base.capabilities.conversion.supportsGroupingSetsConversion = *delta.supportsGroupingSets;
  }
  if (delta.supportsLateral.has_value()) {
    base.capabilityOverrides.supportsLateral = *delta.supportsLateral;
    base.capabilities.parser.supportsLateral = *delta.supportsLateral;
  }

  if (delta.extraKeywords.has_value()) base.extraKeywords = *delta.extraKeywords;
  if (delta.typeAliases.has_value()) base.typeAliases = *delta.typeAliases;
  if (delta.scalarFunctionRewrites.has_value()) {
    base.scalarFunctionRewrites = *delta.scalarFunctionRewrites;
  }
  return base;
}

const std::vector<BuiltinDialectManifest> &allBuiltinDialectManifests() {
  static const std::vector<BuiltinDialectManifest> manifests = [] {
    std::vector<BuiltinDialectManifest> list;
    list.reserve(static_cast<std::size_t>(Dialect::Count));
    for (const auto &entry : kBuiltinIdentities) {
      list.push_back(buildBuiltinEntry(entry));
    }
    return list;
  }();
  return manifests;
}

const BuiltinDialectManifest &builtinDialectManifest(Dialect dialect) {
  const auto &all = allBuiltinDialectManifests();
  const int idx = static_cast<int>(dialect);
  if (idx >= 0 && static_cast<std::size_t>(idx) < all.size() && all[static_cast<std::size_t>(idx)].dialect == dialect) {
    return all[static_cast<std::size_t>(idx)];
  }
  for (const auto &m : all) {
    if (m.dialect == dialect) return m;
  }
  return all[static_cast<std::size_t>(Dialect::PostgreSQL)];
}

const BuiltinDialectManifest &builtinDialectManifest(DialectProfile profile) {
  const DialectSpec *pluginSpec = DialectRegistry::instance().findRegisteredSpec(profile);
  if (pluginSpec == nullptr && profile.extension == SqlExtension::None) {
    return builtinDialectManifest(profile.dialect);
  }

  const OverlayManifestKey key{
      profile.dialect,
      profile.extension,
      reinterpret_cast<std::uintptr_t>(pluginSpec),
  };

  auto &store = overlayStore();
  {
    std::lock_guard<std::mutex> lock(store.mutex);
    const auto it = store.byKey.find(key);
    if (it != store.byKey.end()) {
      return *it->second;
    }
  }

  const BuiltinDialectManifest &base = builtinDialectManifest(profile.dialect);
  auto built = std::make_unique<BuiltinDialectManifest>(base);
  if (pluginSpec != nullptr) {
    populateFromSpec(*built, profile, *pluginSpec);
  } else {
    populateFromSpec(*built, profile, buildBuiltinDialectSpec(profile));
  }

  std::lock_guard<std::mutex> lock(store.mutex);
  auto [it, inserted] = store.byKey.emplace(key, std::move(built));
  (void)inserted;
  return *it->second;
}

const BuiltinDialectManifest *findBuiltinDialectManifest(std::string_view id) {
  if (id.empty()) return nullptr;
  const std::string key = lowerAsciiKey(id);
  for (const auto &m : allBuiltinDialectManifests()) {
    if (lowerAsciiKey(m.id) == key) return &m;
  }
  auto &store = derivedStore();
  std::lock_guard<std::mutex> lock(store.mutex);
  const auto it = store.byId.find(key);
  if (it != store.byId.end()) return it->second.get();
  return nullptr;
}

DialectManifest toExternalDialectManifest(const BuiltinDialectManifest &manifest) {
  DialectManifest out;
  out.id = std::string(manifest.id);
  out.displayName = std::string(manifest.displayName.empty() ? manifest.id : manifest.displayName);
  out.baseDialect = dialectName(manifest.dialect);
  out.baseProfile = DialectProfile{manifest.dialect, SqlExtension::None};
  out.quoteStyle = manifest.quoteStyle;
  out.dollarQuoting = manifest.dollarQuoting;
  out.nestedComments = manifest.nestedComments;
  out.hashComments = manifest.hashComments;
  out.keywords = manifest.extraKeywords;
  out.typeAliases = manifest.typeAliases;
  out.scalarFunctionRewrites = manifest.scalarFunctionRewrites;
  out.capabilityOverrides = manifest.capabilityOverrides;
  if (!out.capabilityOverrides.supportsReturning.has_value()) {
    out.capabilityOverrides.supportsReturning = manifest.capabilities.conversion.supportsReturning;
  }
  if (!out.capabilityOverrides.supportsLateral.has_value()) {
    out.capabilityOverrides.supportsLateral = manifest.capabilities.parser.supportsLateral;
  }
  return out;
}

bool registerDerivedDialectManifest(BuiltinDialectManifest manifest, std::string *errorOut) {
  if (manifest.id.empty()) {
    if (errorOut) *errorOut = "derived dialect manifest requires non-empty id";
    return false;
  }
  const int dIdx = static_cast<int>(manifest.dialect);
  if (dIdx < 0 || dIdx >= static_cast<int>(Dialect::Count)) {
    if (errorOut) *errorOut = "derived dialect manifest specifies invalid base Dialect";
    return false;
  }

  // Ensure built-in snapshots are captured before any runtime plugin overrides
  // mutate dialectSpecFor(profile).
  (void)allBuiltinDialectManifests();

  manifest.id = internManifestString(manifest.id);
  manifest.displayName = internManifestString(
      manifest.displayName.empty() ? manifest.id : manifest.displayName);
  manifest.completionPackKey = internManifestString(
      manifest.completionPackKey.empty() ? std::string_view(dialectName(manifest.dialect))
                                         : manifest.completionPackKey);

  const DialectManifest ext = toExternalDialectManifest(manifest);
  DialectPlugin plugin = dialectManifestToPlugin(ext);
  if (!DialectRegistry::instance().registerPlugin(std::move(plugin))) {
    if (errorOut) {
      *errorOut = "failed to register derived dialect plugin '" + std::string(manifest.id) + "'";
    }
    return false;
  }

  const std::string key = lowerAsciiKey(manifest.id);
  auto stored = std::make_shared<const BuiltinDialectManifest>(std::move(manifest));
  auto &store = derivedStore();
  std::lock_guard<std::mutex> lock(store.mutex);
  if (auto it = store.byId.find(key); it != store.byId.end()) {
    store.retired.push_back(it->second);
  }
  store.byId[key] = std::move(stored);
  return true;
}

bool unregisterDerivedDialectManifest(std::string_view id) {
  if (id.empty()) return false;
  const std::string key = lowerAsciiKey(id);
  bool removedManifest = false;
  {
    auto &store = derivedStore();
    std::lock_guard<std::mutex> lock(store.mutex);
    if (auto it = store.byId.find(key); it != store.byId.end()) {
      store.retired.push_back(it->second);
      store.byId.erase(it);
      removedManifest = true;
    }
  }
  const bool removedPlugin = DialectRegistry::instance().unregisterPlugin(id);
  return removedManifest || removedPlugin;
}

std::vector<ManifestAuditMismatch> auditBuiltinManifestConsistency() {
  std::vector<ManifestAuditMismatch> mismatches;
  const auto &all = allBuiltinDialectManifests();
  const std::size_t expectedCount = static_cast<std::size_t>(Dialect::Count);
  if (all.size() != expectedCount) {
    mismatches.push_back(ManifestAuditMismatch{
        Dialect::PostgreSQL, "count", std::to_string(expectedCount), std::to_string(all.size())});
  }

  std::unordered_set<std::string> seenIds;
  for (std::size_t i = 0; i < expectedCount; ++i) {
    const Dialect d = static_cast<Dialect>(static_cast<int>(i));
    const DialectProfile profile{d, SqlExtension::None};
    const BuiltinDialectManifest &m = builtinDialectManifest(d);

    if (m.dialect != d) {
      mismatches.push_back(ManifestAuditMismatch{
          d, "dialect", dialectName(d), dialectName(m.dialect)});
    }
    if (m.id.empty()) {
      mismatches.push_back(ManifestAuditMismatch{d, "id", dialectName(d), ""});
    } else {
      const std::string normId = lowerAsciiKey(m.id);
      if (!seenIds.insert(normId).second) {
        mismatches.push_back(ManifestAuditMismatch{d, "id.unique", "unique", std::string(m.id)});
      }
    }
    checkStr(d, "id", dialectName(d), m.id, mismatches);
    if (m.displayName.empty()) {
      mismatches.push_back(ManifestAuditMismatch{d, "displayName", "non-empty", ""});
    }
    if (m.completionPackKey.empty()) {
      mismatches.push_back(ManifestAuditMismatch{d, "completionPackKey", dialectName(d), ""});
    }

    const DialectSpec spec = buildBuiltinDialectSpec(profile);
    const lexical::DialectLexicalFlags lex = lexical::flagsForProfile(profile);
    checkQuote(d, "quoteStyle", spec.quoteStyle, m.quoteStyle, mismatches);
    checkBool(d, "dollarQuoting", lex.dollarQuoting, m.dollarQuoting, mismatches);
    checkBool(d, "nestedComments", lex.nestedComments, m.nestedComments, mismatches);
    checkBool(d, "hashComments", lex.hashLineComment, m.hashComments, mismatches);
    checkBool(d, "backslashEscapes", lex.backslashEscapesInSingle, m.backslashEscapes, mismatches);

    auditTypeTraits(d, detail::computeBaseTypeTraits(d), m.capabilities.type, mismatches);
    auditConversionTraits(d, detail::computeBaseConversionTraits(d), m.capabilities.conversion, mismatches);
    auditParserTraits(d, detail::computeBaseParserTraits(d), m.capabilities.parser, mismatches);
    auditLexerTraits(d, detail::computeBaseLexerTraits(d), m.capabilities.lexer, mismatches);
    auditSyntaxTraits(d, detail::computeBaseSyntaxTraits(d), m.capabilities.syntax, mismatches);
    auditRoutineTraits(d, detail::computeBaseRoutineTraits(d), m.capabilities.routine, mismatches);
    auditTransactionTraits(d, detail::computeBaseTransactionTraits(d), m.capabilities.transaction, mismatches);
    auditTemporalTraits(d, detail::computeBaseTemporalTraits(d), m.capabilities.temporal, mismatches);
    auditPrinterTraits(d, detail::computeBasePrinterTraits(d), m.printer, mismatches);
    auditScriptTraits(d, detail::computeBaseScriptTraits(d), m.script, mismatches);
    auditSemanticTraits(d, detail::computeBaseSemanticTraits(d), m.semantic, mismatches);

    if (DialectRegistry::instance().findRegisteredSpec(profile) == nullptr) {
      checkBool(d, "profile.fastPathSameAddress", true,
                &builtinDialectManifest(profile) == &m, mismatches);
      auditTypeTraits(d, dialectTypeTraits(d), m.capabilities.type, mismatches);
      auditConversionTraits(d, dialectConversionTraits(d), m.capabilities.conversion, mismatches);
      auditParserTraits(d, dialectParserTraits(d), m.capabilities.parser, mismatches);
      auditLexerTraits(d, lexerDialectTraits(d), m.capabilities.lexer, mismatches);
      auditSyntaxTraits(d, syntaxDialectTraits(d), m.capabilities.syntax, mismatches);
      auditRoutineTraits(d, dialectRoutineTraits(d), m.capabilities.routine, mismatches);
      auditTransactionTraits(d, dialectTransactionTraits(d), m.capabilities.transaction, mismatches);
      auditTemporalTraits(d, dialectTemporalTraits(d), m.capabilities.temporal, mismatches);
      auditPrinterTraits(d, dialectPrinterTraits(d), m.printer, mismatches);
      auditScriptTraits(d, dialectScriptTraits(d), m.script, mismatches);
      auditSemanticTraits(d, dialectSemanticTraits(d), m.semantic, mismatches);
    }
  }
  return mismatches;
}

} // namespace quesail::sql::compiler
