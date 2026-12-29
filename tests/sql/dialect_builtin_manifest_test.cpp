// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/dialect_builtin_manifest.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include <cstdlib>
#include <iostream>
#include <string>
#include <unordered_set>

namespace {

using namespace quesail::sql::compiler;

int gFailures = 0;

void check(bool condition, const std::string &message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    ++gFailures;
  }
}

bool isValidFamilyBase(DialectFamilyBase family) noexcept {
  switch (family) {
  case DialectFamilyBase::AnsiSql:
  case DialectFamilyBase::MySqlFamily:
  case DialectFamilyBase::PostgresFamily:
  case DialectFamilyBase::OracleFamily:
  case DialectFamilyBase::TsqlFamily:
  case DialectFamilyBase::SqliteFamily:
  case DialectFamilyBase::OlapFamily:
  case DialectFamilyBase::StreamingCqlFamily:
  case DialectFamilyBase::LegacyEnterpriseFamily:
    return true;
  }
  return false;
}

void testAllBuiltinManifestsPresentAndUnique() {
  const auto &all = allBuiltinDialectManifests();
  const std::size_t expectedCount = static_cast<std::size_t>(Dialect::Count);
  check(all.size() == expectedCount,
        "allBuiltinDialectManifests count mismatch: expected " +
            std::to_string(expectedCount) + ", got " + std::to_string(all.size()));

  std::unordered_set<std::string> seenIds;
  for (std::size_t i = 0; i < expectedCount; ++i) {
    const Dialect d = static_cast<Dialect>(static_cast<int>(i));
    const DialectProfile profile{d, SqlExtension::None};
    const BuiltinDialectManifest &m = builtinDialectManifest(d);
    const BuiltinDialectManifest &mProfile = builtinDialectManifest(profile);
    const std::string label = dialectName(d);
    check(&mProfile == &m, "builtinDialectManifest(profile) must reuse built-in table for " + label);
    check(m.dialect == d, "manifest dialect slot mismatch for " + label);
    check(!m.id.empty(), "empty manifest id for " + label);
    check(m.id == dialectName(d), "manifest id != dialectName for " + label);
    check(!m.displayName.empty(), "empty displayName for " + label);
    check(!m.completionPackKey.empty(), "empty completionPackKey for " + label);
    check(isValidFamilyBase(m.family), "invalid family base for " + label);
    check(seenIds.insert(std::string(m.id)).second, "duplicate manifest id: " + std::string(m.id));
    const BuiltinDialectManifest *found = findBuiltinDialectManifest(m.id);
    check(found == &m, "findBuiltinDialectManifest returned unexpected pointer for " + label);
  }

  check(findBuiltinDialectManifest("") == nullptr, "empty id lookup must return nullptr");
  check(findBuiltinDialectManifest("no_such_dialect_xyz") == nullptr,
        "unknown id lookup must return nullptr");
  const BuiltinDialectManifest *pgUpper = findBuiltinDialectManifest("POSTGRESQL");
  check(pgUpper != nullptr && pgUpper->dialect == Dialect::PostgreSQL,
        "case-insensitive lookup for POSTGRESQL failed");
}

void testFamilyClassificationsAndSpotChecks() {
  const auto &pg = builtinDialectManifest(Dialect::PostgreSQL);
  check(pg.family == DialectFamilyBase::PostgresFamily, "PostgreSQL family base");
  check(pg.quoteStyle == IdentifierQuoteStyle::DoubleQuote, "PostgreSQL quoteStyle");
  check(pg.dollarQuoting && pg.nestedComments && !pg.hashComments, "PostgreSQL lexical flags");
  check(pg.capabilities.type.strictBooleanType, "PostgreSQL strictBooleanType");
  check(pg.capabilities.conversion.supportsReturning, "PostgreSQL supportsReturning");
  check(pg.printer.supportsWindowExcludeClause, "PostgreSQL printer window exclude");
  check(pg.semantic.isPostgresFamily, "PostgreSQL semantic family");

  const auto &my = builtinDialectManifest(Dialect::MySQL);
  check(my.family == DialectFamilyBase::MySqlFamily, "MySQL family base");
  check(my.quoteStyle == IdentifierQuoteStyle::Backtick, "MySQL quoteStyle");
  check(my.hashComments && my.backslashEscapes && !my.dollarQuoting, "MySQL lexical flags");
  check(my.capabilities.conversion.supportsOnDuplicateKey, "MySQL supportsOnDuplicateKey");

  const auto &ora = builtinDialectManifest(Dialect::Oracle);
  check(ora.family == DialectFamilyBase::OracleFamily, "Oracle family base");
  check(ora.capabilities.type.emptyStringIsNull, "Oracle emptyStringIsNull");
  check(ora.script.usesOracleSlashSeparator, "Oracle slash separator");

  const auto &tsql = builtinDialectManifest(Dialect::SQLServer);
  check(tsql.family == DialectFamilyBase::TsqlFamily, "SQLServer family base");
  check(tsql.quoteStyle == IdentifierQuoteStyle::Bracket, "SQLServer quoteStyle");
  check(tsql.nestedComments, "SQLServer nestedComments");

  const auto &sq = builtinDialectManifest(Dialect::SQLite);
  check(sq.family == DialectFamilyBase::SqliteFamily, "SQLite family base");
  check(sq.capabilities.type.sqliteAffinityTyping, "SQLite affinity typing");

  check(builtinDialectManifest(Dialect::Trino).family == DialectFamilyBase::OlapFamily,
        "Trino family base");
  check(builtinDialectManifest(Dialect::Flink).family == DialectFamilyBase::StreamingCqlFamily,
        "Flink family base");
  check(builtinDialectManifest(Dialect::Cassandra).family == DialectFamilyBase::StreamingCqlFamily,
        "Cassandra family base");
  check(builtinDialectManifest(Dialect::Db2).family == DialectFamilyBase::LegacyEnterpriseFamily,
        "Db2 family base");
  check(builtinDialectManifest(Dialect::H2).family == DialectFamilyBase::AnsiSql,
        "H2 family base");
}

void checkProfileAccessorsMatchManifest(DialectProfile profile, const std::string &label) {
  const BuiltinDialectManifest &m = builtinDialectManifest(profile);
  const BuiltinDialectManifest &mAgain = builtinDialectManifest(profile);
  check(&m == &mAgain, label + ": builtinDialectManifest(profile) must return stable cached ref");

  const auto ty = dialectTypeTraits(profile);
  const auto cv = dialectConversionTraits(profile);
  const auto pa = dialectParserTraits(profile);
  const auto lx = lexerDialectTraits(profile);
  const auto sx = syntaxDialectTraits(profile);
  const auto rt = dialectRoutineTraits(profile);
  const auto tx = dialectTransactionTraits(profile);
  const auto tm = dialectTemporalTraits(profile);
  const auto pr = dialectPrinterTraits(profile);
  const auto sc = dialectScriptTraits(profile);
  const auto sm = dialectSemanticTraits(profile);

  check(ty.strictBooleanType == m.capabilities.type.strictBooleanType &&
            ty.emptyStringIsNull == m.capabilities.type.emptyStringIsNull &&
            ty.supportsMoneyType == m.capabilities.type.supportsMoneyType &&
            ty.supportsTinyIntAsBool == m.capabilities.type.supportsTinyIntAsBool &&
            ty.supportsOracleNumber == m.capabilities.type.supportsOracleNumber &&
            ty.preservesFixedLengthOnCast == m.capabilities.type.preservesFixedLengthOnCast &&
            ty.hasH2TypeSystem == m.capabilities.type.hasH2TypeSystem &&
            ty.hasTiDbTypeRules == m.capabilities.type.hasTiDbTypeRules &&
            ty.maxDecimalPrecision == m.capabilities.type.maxDecimalPrecision,
        label + ": dialectTypeTraits mismatch");
  check(cv.supportsLimitOffset == m.capabilities.conversion.supportsLimitOffset &&
            cv.supportsFetchFirst == m.capabilities.conversion.supportsFetchFirst &&
            cv.supportsIfNull == m.capabilities.conversion.supportsIfNull &&
            cv.supportsNvl == m.capabilities.conversion.supportsNvl &&
            cv.supportsQualify == m.capabilities.conversion.supportsQualify &&
            cv.supportsReturning == m.capabilities.conversion.supportsReturning &&
            cv.supportsAutoIncrement == m.capabilities.conversion.supportsAutoIncrement &&
            cv.supportsOnDuplicateKey == m.capabilities.conversion.supportsOnDuplicateKey &&
            cv.supportsNullSafeEqualOp == m.capabilities.conversion.supportsNullSafeEqualOp &&
            cv.isClickHouseAnalytics == m.capabilities.conversion.isClickHouseAnalytics &&
            cv.isDuckDbAnalytics == m.capabilities.conversion.isDuckDbAnalytics &&
            cv.quoteStyle == m.capabilities.conversion.quoteStyle &&
            cv.concatOperator == m.capabilities.conversion.concatOperator &&
            cv.boolTrueLiteral == m.capabilities.conversion.boolTrueLiteral &&
            cv.sequenceNoCacheSpelling == m.capabilities.conversion.sequenceNoCacheSpelling,
        label + ": dialectConversionTraits mismatch");
  check(pa.supportsPrewhere == m.capabilities.parser.supportsPrewhere &&
            pa.supportsSettingsClause == m.capabilities.parser.supportsSettingsClause &&
            pa.supportsDoubleColonCast == m.capabilities.parser.supportsDoubleColonCast &&
            pa.supportsConnectBy == m.capabilities.parser.supportsConnectBy &&
            pa.supportsOracleOuterJoinPlus == m.capabilities.parser.supportsOracleOuterJoinPlus &&
            pa.supportsNullSafeEqualOp == m.capabilities.parser.supportsNullSafeEqualOp &&
            pa.supportsReturningInto == m.capabilities.parser.supportsReturningInto,
        label + ": dialectParserTraits mismatch");
  check(lx.supportsQuestionParam == m.capabilities.lexer.supportsQuestionParam &&
            lx.supportsBracketOperatorTokens == m.capabilities.lexer.supportsBracketOperatorTokens &&
            lx.supportsBacktickIdentifier == m.capabilities.lexer.supportsBacktickIdentifier,
        label + ": lexerDialectTraits mismatch");
  check(sx.isOracleNonDameng == m.capabilities.syntax.isOracleNonDameng &&
            sx.supportsCteMaterialized == m.capabilities.syntax.supportsCteMaterialized &&
            sx.supportsPostgresDropDatabase == m.capabilities.syntax.supportsPostgresDropDatabase &&
            sx.allowsMinusOperator == m.capabilities.syntax.allowsMinusOperator,
        label + ": syntaxDialectTraits mismatch");
  check(rt.allowsMySqlRoutineScope == m.capabilities.routine.allowsMySqlRoutineScope &&
            rt.rejectsStoredRoutines == m.capabilities.routine.rejectsStoredRoutines &&
            rt.supportsOracleCompatPackage == m.capabilities.routine.supportsOracleCompatPackage &&
            rt.supportsPostgresAnonymousBlock == m.capabilities.routine.supportsPostgresAnonymousBlock &&
            rt.supportsOracleExistenceGuard == m.capabilities.routine.supportsOracleExistenceGuard &&
            rt.isExactOracleProfile == m.capabilities.routine.isExactOracleProfile &&
            rt.isExactPostgresProfile == m.capabilities.routine.isExactPostgresProfile,
        label + ": dialectRoutineTraits mismatch");
  check(tx.supportsTiDbSetTransactionProbe == m.capabilities.transaction.supportsTiDbSetTransactionProbe &&
            tx.supportsOracleSetTransaction == m.capabilities.transaction.supportsOracleSetTransaction &&
            tx.supportsH2Transactions == m.capabilities.transaction.supportsH2Transactions,
        label + ": dialectTransactionTraits mismatch");
  check(tm.supportsStandardIntervalSpec == m.capabilities.temporal.supportsStandardIntervalSpec &&
            tm.requiresIntervalLeadingField == m.capabilities.temporal.requiresIntervalLeadingField,
        label + ": dialectTemporalTraits mismatch");
  check(pr.isExactOracleProfile == m.printer.isExactOracleProfile &&
            pr.isExactPostgresProfile == m.printer.isExactPostgresProfile &&
            pr.isExactMySqlProfile == m.printer.isExactMySqlProfile &&
            pr.supportsNativeMinusSetOp == m.printer.supportsNativeMinusSetOp &&
            pr.isTiDbEngine == m.printer.isTiDbEngine &&
            pr.supportsTiDbAutoRandom == m.printer.supportsTiDbAutoRandom,
        label + ": dialectPrinterTraits mismatch");
  check(sc.recordsOracleReturningModifiers == m.script.recordsOracleReturningModifiers &&
            sc.usesOracleSlashSeparator == m.script.usesOracleSlashSeparator &&
            sc.supportsPostgresPackageScript == m.script.supportsPostgresPackageScript,
        label + ": dialectScriptTraits mismatch");
  check(sm.isNativePostgres == m.semantic.isNativePostgres &&
            sm.isNativeOracle == m.semantic.isNativeOracle &&
            sm.isNativeMySql == m.semantic.isNativeMySql &&
            sm.isPostgresFamily == m.semantic.isPostgresFamily &&
            sm.isTiDb == m.semantic.isTiDb,
        label + ": dialectSemanticTraits mismatch");
}

void testExtensionOverlays() {
  // Dameng (Oracle + Dameng)
  {
    const DialectProfile p{Dialect::Oracle, SqlExtension::Dameng};
    const auto &m = builtinDialectManifest(p);
    check(m.dialect == Dialect::Oracle, "Dameng base dialect");
    check(&m != &builtinDialectManifest(Dialect::Oracle), "Dameng uses overlay entry");
    check(m.capabilities.type.supportsOracleNumber && m.capabilities.type.emptyStringIsNull,
          "Dameng Oracle type rules");
    check(m.capabilities.conversion.supportsLimitOffset && m.capabilities.conversion.supportsIfNull,
          "Dameng conversion LIMIT/IFNULL");
    check(m.capabilities.lexer.supportsQuestionParam, "Dameng ? param");
    check(!m.capabilities.syntax.isOracleNonDameng, "Dameng !isOracleNonDameng");
    check(!m.capabilities.routine.supportsOracleExistenceGuard, "Dameng !supportsOracleExistenceGuard");
    check(!m.printer.supportsNativeMinusSetOp && !m.printer.isExactOracleProfile,
          "Dameng printer overrides");
    check(!m.script.recordsOracleReturningModifiers, "Dameng script recordsOracleReturningModifiers");
    checkProfileAccessorsMatchManifest(p, "Dameng");
  }

  // CockroachDb (PostgreSQL + CockroachDb)
  {
    const DialectProfile p{Dialect::PostgreSQL, SqlExtension::CockroachDb};
    const auto &m = builtinDialectManifest(p);
    check(m.capabilities.type.strictBooleanType && !m.capabilities.type.supportsMoneyType,
          "CockroachDb type overrides");
    check(!m.printer.isExactPostgresProfile && !m.semantic.isNativePostgres,
          "CockroachDb non-exact PG");
    checkProfileAccessorsMatchManifest(p, "CockroachDb");
  }

  // ClickHouse (MySQL + ClickHouse)
  {
    const DialectProfile p{Dialect::MySQL, SqlExtension::ClickHouse};
    const auto &m = builtinDialectManifest(p);
    check(m.capabilities.type.strictBooleanType && !m.capabilities.type.supportsTinyIntAsBool &&
              m.capabilities.type.preservesFixedLengthOnCast,
          "ClickHouse type overrides");
    check(m.capabilities.conversion.isClickHouseAnalytics &&
              m.capabilities.conversion.supportsQualify &&
              !m.capabilities.conversion.supportsAutoIncrement &&
              !m.capabilities.conversion.supportsOnDuplicateKey &&
              !m.capabilities.conversion.supportsNullSafeEqualOp,
          "ClickHouse conversion overrides");
    check(m.capabilities.parser.supportsPrewhere &&
              m.capabilities.parser.supportsSettingsClause &&
              m.capabilities.parser.supportsDoubleColonCast,
          "ClickHouse parser overrides");
    check(m.capabilities.syntax.supportsCteMaterialized, "ClickHouse CTE materialized");
    check(m.capabilities.lexer.supportsBracketOperatorTokens, "ClickHouse bracket operators");
    checkProfileAccessorsMatchManifest(p, "ClickHouse");
  }

  // OceanBaseOracle (Oracle + OceanBaseOracle)
  {
    const DialectProfile p{Dialect::Oracle, SqlExtension::OceanBaseOracle};
    const auto &m = builtinDialectManifest(p);
    check(m.capabilities.type.supportsOracleNumber && m.capabilities.type.emptyStringIsNull,
          "OceanBaseOracle type rules");
    check(m.capabilities.conversion.supportsFetchFirst &&
              m.capabilities.conversion.supportsDualFrom &&
              m.capabilities.conversion.supportsNvl &&
              m.capabilities.conversion.supportsSysdate &&
              m.capabilities.conversion.supportsSequenceNextval,
          "OceanBaseOracle conversion flags");
    check(!m.capabilities.routine.isExactOracleProfile && !m.printer.isExactOracleProfile,
          "OceanBaseOracle non-exact Oracle");
    checkProfileAccessorsMatchManifest(p, "OceanBaseOracle");
  }

  // OpenGauss (PostgreSQL + OpenGauss)
  {
    const DialectProfile p{Dialect::PostgreSQL, SqlExtension::OpenGauss};
    const auto &m = builtinDialectManifest(p);
    check(m.capabilities.type.strictBooleanType, "OpenGauss strictBooleanType");
    check(m.capabilities.routine.supportsOracleCompatPackage &&
              m.capabilities.routine.supportsPostgresAnonymousBlock,
          "OpenGauss routine compat flags");
    check(m.capabilities.syntax.supportsPostgresDropDatabase &&
              m.capabilities.syntax.allowsMinusOperator,
          "OpenGauss syntax flags");
    check(!m.semantic.isNativePostgres, "OpenGauss non-native PG");
    checkProfileAccessorsMatchManifest(p, "OpenGauss");
  }

  // H2MsSqlServer (H2 + H2MsSqlServer)
  {
    const DialectProfile p{Dialect::H2, SqlExtension::H2MsSqlServer};
    const auto &m = builtinDialectManifest(p);
    check(m.dialect == Dialect::H2, "H2MsSqlServer base dialect");
    check(m.capabilities.type.hasH2TypeSystem && m.capabilities.type.usesUtf16CharLength,
          "H2MsSqlServer H2 type system");
    check(m.capabilities.transaction.supportsH2Transactions, "H2MsSqlServer H2 tx");
    checkProfileAccessorsMatchManifest(p, "H2MsSqlServer");
  }

  // HighGo (PostgreSQL + HighGo)
  {
    const DialectProfile p{Dialect::PostgreSQL, SqlExtension::HighGo};
    const auto &m = builtinDialectManifest(p);
    check(m.capabilities.type.strictBooleanType, "HighGo strictBooleanType");
    check(m.capabilities.routine.supportsOracleCompatPackage,
          "HighGo supportsOracleCompatPackage");
    check(!m.capabilities.routine.isExactPostgresProfile, "HighGo non-exact PG");
    checkProfileAccessorsMatchManifest(p, "HighGo");
  }

  // Vastbase (PostgreSQL + Vastbase)
  {
    const DialectProfile p{Dialect::PostgreSQL, SqlExtension::Vastbase};
    const auto &m = builtinDialectManifest(p);
    check(m.capabilities.type.strictBooleanType, "Vastbase strictBooleanType");
    check(!m.capabilities.routine.isExactPostgresProfile && !m.semantic.isNativePostgres,
          "Vastbase non-exact PG");
    checkProfileAccessorsMatchManifest(p, "Vastbase");
  }

  // TiDB (built-in Dialect::TiDB)
  {
    const DialectProfile p{Dialect::TiDB, SqlExtension::None};
    const auto &m = builtinDialectManifest(p);
    check(&m == &builtinDialectManifest(Dialect::TiDB), "TiDB uses built-in table entry");
    check(m.capabilities.type.hasTiDbTypeRules, "TiDB type rules");
    check(m.capabilities.routine.rejectsStoredRoutines &&
              !m.capabilities.routine.allowsMySqlRoutineScope,
          "TiDB routine rules");
    check(m.capabilities.transaction.supportsTiDbSetTransactionProbe, "TiDB tx probe");
    check(m.printer.isTiDbEngine && m.printer.supportsTiDbAutoRandom, "TiDB printer flags");
    checkProfileAccessorsMatchManifest(p, "TiDB");
  }
}

void testAuditZeroMismatches() {
  const auto mismatches = auditBuiltinManifestConsistency();
  for (const auto &mm : mismatches) {
    std::cerr << "MISMATCH [" << dialectName(mm.dialect) << "] " << mm.dimension
              << ": expected=" << mm.expected << ", actual=" << mm.actual << '\n';
  }
  check(mismatches.empty(),
        "auditBuiltinManifestConsistency must return 0 mismatches, got " +
            std::to_string(mismatches.size()));
}

void testFamilyInheritanceDeltaAndDerivedRegistration() {
  auto &reg = DialectRegistry::instance();
  const Dialect targetDialect = Dialect::VoltDb;
  const DialectProfile targetProfile{targetDialect, SqlExtension::None};
  const std::string origFamily(dialectSpecFor(targetProfile).engineFamily);
  const std::string origQuote = dialectSpecFor(targetProfile).quoteIdentifier("users");

  // Validation error paths
  std::string err;
  BuiltinDialectManifest invalidEmpty;
  invalidEmpty.id = "";
  check(!registerDerivedDialectManifest(invalidEmpty, &err),
        "empty id must fail registerDerivedDialectManifest");
  check(!err.empty(), "empty id failure must populate errorOut");

  BuiltinDialectManifest invalidDialect;
  invalidDialect.id = "bad_dialect_entry";
  invalidDialect.dialect = Dialect::Count;
  err.clear();
  check(!registerDerivedDialectManifest(invalidDialect, &err),
        "Dialect::Count must fail registerDerivedDialectManifest");

  // Build derived manifest from PostgresFamily base + sparse delta using temporary strings
  BuiltinDialectManifest derived;
  {
    std::string tempId = "pg_derived_analytics";
    std::string tempDisplay = "PG Derived Analytics";
    std::string tempPackKey = "postgresql";

    const BuiltinDialectManifest base = familyBaseDefaults(DialectFamilyBase::PostgresFamily);
    check(base.family == DialectFamilyBase::PostgresFamily, "family base tag");
    check(base.quoteStyle == IdentifierQuoteStyle::DoubleQuote, "PostgresFamily default quote");
    check(base.dollarQuoting && base.nestedComments, "PostgresFamily lexical defaults");
    check(base.capabilities.conversion.supportsReturning, "PostgresFamily returning default");

    BuiltinDialectDelta delta;
    delta.dialect = targetDialect;
    delta.id = tempId;
    delta.displayName = tempDisplay;
    delta.completionPackKey = tempPackKey;
    delta.quoteStyle = IdentifierQuoteStyle::Backtick;
    delta.hashComments = true;
    delta.supportsReturning = true;
    delta.supportsGroupingSets = false;
    delta.supportsLateral = true;
    delta.supportsCtes = false;
    delta.extraKeywords = std::vector<std::string>{"HYPERTABLE", "BUCKETING"};
    delta.typeAliases = std::vector<std::pair<std::string, std::string>>{
        {"ANALYTICS_STR", "VARCHAR"},
        {"FLAG_BOOL", "BOOLEAN"},
    };
    delta.scalarFunctionRewrites = std::vector<std::pair<std::string, std::string>>{
        {"PG_LEN", "CHAR_LENGTH"},
        {"PG_NVL", "COALESCE"},
    };

    derived = applyManifestDelta(base, delta);
    check(derived.quoteStyle == IdentifierQuoteStyle::Backtick, "delta quoteStyle override");
    check(derived.hashComments, "delta hashComments override");
    check(derived.dollarQuoting, "delta preserves base dollarQuoting");
    check(derived.capabilities.conversion.supportsReturning, "delta supportsReturning");
    check(!derived.capabilities.conversion.supportsGroupingSetsConversion,
          "delta supportsGroupingSets");
    check(derived.capabilities.parser.supportsLateral, "delta supportsLateral");
    check(!derived.capabilities.conversion.supportsRecursiveWith, "delta supportsCtes");

    const DialectManifest ext = toExternalDialectManifest(derived);
    check(ext.id == "pg_derived_analytics", "external manifest id");
    check(ext.displayName == "PG Derived Analytics", "external manifest displayName");
    check(ext.baseDialect == "voltdb", "external manifest baseDialect");
    check(ext.quoteStyle == IdentifierQuoteStyle::Backtick, "external manifest quoteStyle");
    check(ext.dollarQuoting && ext.nestedComments && ext.hashComments,
          "external manifest lexical flags");
    check(ext.keywords.size() == 2, "external manifest keywords");
    check(ext.typeAliases.size() == 2, "external manifest typeAliases");
    check(ext.scalarFunctionRewrites.size() == 2, "external manifest scalarFunctionRewrites");
    check(ext.capabilityOverrides.supportsReturning.value_or(false),
          "external capabilityOverrides.supportsReturning");
    check(!ext.capabilityOverrides.supportsGroupingSets.value_or(true),
          "external capabilityOverrides.supportsGroupingSets");
    check(ext.capabilityOverrides.supportsLateral.value_or(false),
          "external capabilityOverrides.supportsLateral");
    check(!ext.capabilityOverrides.supportsCtes.value_or(true),
          "external capabilityOverrides.supportsCtes");

    err.clear();
    check(registerDerivedDialectManifest(derived, &err),
          "registerDerivedDialectManifest must succeed: " + err);
  }
  // tempId/tempDisplay/tempPackKey are now destroyed; lookup must stay safe.
  const BuiltinDialectManifest *foundDerived = findBuiltinDialectManifest("PG_DERIVED_ANALYTICS");
  check(foundDerived != nullptr, "findBuiltinDialectManifest must locate derived manifest");
  if (foundDerived) {
    check(foundDerived->id == "pg_derived_analytics", "interned derived id intact");
    check(foundDerived->displayName == "PG Derived Analytics",
          "interned derived displayName intact");
    check(foundDerived->completionPackKey == "postgresql",
          "interned derived completionPackKey intact");
    check(foundDerived->quoteStyle == IdentifierQuoteStyle::Backtick,
          "stored derived quoteStyle intact");
  }

  const auto plugin = reg.findPluginById("pg_derived_analytics");
  check(plugin.has_value(), "DialectRegistry must contain registered derived plugin");
  check(dialectSpecFor(targetProfile).quoteIdentifier("a`b") == "`a``b`",
        "derived plugin quoting hook must override quoteStyle");
  check(dialectSpecFor(targetProfile).supportsReturning,
        "derived plugin supportsReturning override");
  check(!dialectSpecFor(targetProfile).supportsGroupingSets,
        "derived plugin supportsGroupingSets override");
  check(dialectSpecFor(targetProfile).supportsLateral,
        "derived plugin supportsLateral override");
  check(!dialectSpecFor(targetProfile).supportsRecursiveKeyword,
        "derived plugin supportsCtes=false must clear supportsRecursiveKeyword");

  const auto mappedExact = reg.mapCastTypeHook(targetProfile, "flag_bool");
  check(mappedExact && *mappedExact == "BOOLEAN", "derived mapCastTypeHook exact match");
  const auto mappedArgs = reg.mapCastTypeHook(targetProfile, "ANALYTICS_STR(64)");
  check(mappedArgs && *mappedArgs == "VARCHAR(64)",
        "derived mapCastTypeHook modifier preservation");
  const auto mappedFn = reg.mapScalarFunctionHook(targetProfile, "pg_nvl");
  check(mappedFn && *mappedFn == "COALESCE", "derived mapScalarFunctionHook rewrite");

  if (plugin) {
    bool foundKw = false;
    for (const auto &kw : plugin->completionPack.generalKeywords) {
      if (kw == "HYPERTABLE") foundKw = true;
    }
    check(foundKw, "derived plugin completionPack must include extra keyword HYPERTABLE");
    check(plugin->completionPack.traits.supportsBacktickQuotes,
          "derived plugin completionPack must reflect backtick quote override");
  }

  // Live trait functions and profile manifest reflect the registered derived plugin overrides,
  // while the immutable Dialect enum manifest entry stays intact.
  check(findBuiltinDialectManifest("voltdb") == &builtinDialectManifest(targetDialect),
        "immutable built-in VoltDb manifest unchanged during derived plugin registration");
  const auto &liveManifest = builtinDialectManifest(targetProfile);
  const auto liveConv = dialectConversionTraits(targetProfile);
  const auto liveParser = dialectParserTraits(targetProfile);
  check(liveManifest.capabilities.conversion.supportsReturning,
        "live profile manifest reflects supportsReturning override");
  check(!liveManifest.capabilities.conversion.supportsRecursiveWith,
        "live profile manifest reflects supportsCtes=false override");
  check(liveManifest.quoteStyle == IdentifierQuoteStyle::Backtick,
        "live profile manifest reflects backtick quoteStyle override");
  check(liveConv.supportsReturning, "live conversion traits reflect supportsReturning override");
  check(!liveConv.supportsRecursiveWith,
        "live conversion traits reflect supportsCtes=false override");
  check(liveConv.quoteStyle == IdentifierQuoteStyle::Backtick,
        "live conversion traits reflect backtick quoteStyle override");
  check(liveParser.supportsReturning, "live parser traits reflect supportsReturning override");
  check(!liveParser.supportsRecursiveKeyword,
        "live parser traits reflect supportsCtes=false override");

  check(unregisterDerivedDialectManifest("pg_derived_analytics"),
        "unregisterDerivedDialectManifest must succeed");
  check(&builtinDialectManifest(targetProfile) == &builtinDialectManifest(targetDialect),
        "profile manifest must return to built-in table entry after unregister");
  check(findBuiltinDialectManifest("pg_derived_analytics") == nullptr,
        "derived manifest must be gone after unregister");
  check(!reg.findPluginById("pg_derived_analytics").has_value(),
        "derived plugin must be gone after unregister");
  check(dialectSpecFor(targetProfile).engineFamily == origFamily,
        "engineFamily must restore after unregister");
  check(dialectSpecFor(targetProfile).quoteIdentifier("users") == origQuote,
        "quoteIdentifier must restore after unregister");
  check(auditBuiltinManifestConsistency().empty(),
        "auditBuiltinManifestConsistency must stay clean after unregister");
}

} // namespace

int main() {
  testAllBuiltinManifestsPresentAndUnique();
  testFamilyClassificationsAndSpotChecks();
  testExtensionOverlays();
  testAuditZeroMismatches();
  testFamilyInheritanceDeltaAndDerivedRegistration();
  if (gFailures != 0) {
    std::cerr << gFailures << " failure(s)\n";
    return EXIT_FAILURE;
  }
  std::cout << "dialect_builtin_manifest_test passed ("
            << static_cast<std::size_t>(Dialect::Count) << " built-in dialects)\n";
  return EXIT_SUCCESS;
}
