#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include <cstdlib>
#include <iostream>
#include <string>

namespace {

using namespace quesail::sql::compiler;

int gFailures = 0;

void check(bool condition, const std::string &message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    ++gFailures;
  }
}

void testPostgres() {
  const auto tt = dialectTypeTraits(Dialect::PostgreSQL);
  const auto ct = dialectConversionTraits(Dialect::PostgreSQL);
  const auto pt = dialectParserTraits(Dialect::PostgreSQL);

  check(tt.strictBooleanType, "PostgreSQL strictBooleanType");
  check(!tt.emptyStringIsNull, "PostgreSQL !emptyStringIsNull");
  check(!tt.supportsUnsignedIntegers, "PostgreSQL !supportsUnsignedIntegers");
  check(tt.supportsTypedArrays, "PostgreSQL supportsTypedArrays");
  check(tt.supportsMoneyType, "PostgreSQL supportsMoneyType");
  check(tt.supportsPgSerial, "PostgreSQL supportsPgSerial");
  check(tt.supportsIntervalType, "PostgreSQL supportsIntervalType");
  check(tt.maxDecimalPrecision == 1000, "PostgreSQL maxDecimalPrecision == 1000");
  check(tt.minDecimalScale == -1000 && tt.maxDecimalScale == 1000, "PostgreSQL decimal scale range");
  check(tt.maxCharLength == 10485760, "PostgreSQL maxCharLength");
  check(tt.charLengthInCharacters, "PostgreSQL charLengthInCharacters");

  check(ct.supportsLimitOffset, "PostgreSQL supportsLimitOffset");
  check(ct.supportsFetchFirst, "PostgreSQL supportsFetchFirst");
  check(!ct.supportsTopClause, "PostgreSQL !supportsTopClause");
  check(ct.supportsNowFunc, "PostgreSQL supportsNowFunc");
  check(ct.supportsIdentityColumn, "PostgreSQL supportsIdentityColumn");
  check(ct.supportsSequenceNextval, "PostgreSQL supportsSequenceNextval");
  check(ct.supportsOnConflict, "PostgreSQL supportsOnConflict");
  check(!ct.supportsOnDuplicateKey, "PostgreSQL !supportsOnDuplicateKey");
  check(ct.supportsReturning, "PostgreSQL supportsReturning");
  check(ct.supportsDeleteUsing, "PostgreSQL supportsDeleteUsing");
  check(ct.quoteStyle == IdentifierQuoteStyle::DoubleQuote, "PostgreSQL double-quote");
  check(ct.concatOperator == "||", "PostgreSQL concat ||");
  check(ct.boolTrueLiteral == "TRUE" && ct.boolFalseLiteral == "FALSE", "PostgreSQL bool literals");

  check(pt.supportsDollarQuotes, "PostgreSQL supportsDollarQuotes");
  check(pt.supportsDoubleColonCast, "PostgreSQL supportsDoubleColonCast");
  check(!pt.supportsBracketIdent, "PostgreSQL !supportsBracketIdent");
  check(!pt.supportsBacktickIdent, "PostgreSQL !supportsBacktickIdent");
  check(pt.supportsPipeConcat, "PostgreSQL supportsPipeConcat");
  check(pt.supportsIlike, "PostgreSQL supportsIlike");
  check(pt.supportsDistinctOn, "PostgreSQL supportsDistinctOn");
  check(pt.supportsArraySubscript, "PostgreSQL supportsArraySubscript");
  check(pt.supportsCteMaterializedHint, "PostgreSQL supportsCteMaterializedHint");
  check(!pt.supportsPrewhere, "PostgreSQL !supportsPrewhere");
}

void testMySqlFamily() {
  const auto myT = dialectTypeTraits(Dialect::MySQL);
  const auto myC = dialectConversionTraits(Dialect::MySQL);
  const auto myP = dialectParserTraits(Dialect::MySQL);

  check(!myT.strictBooleanType, "MySQL !strictBooleanType");
  check(myT.supportsUnsignedIntegers, "MySQL supportsUnsignedIntegers");
  check(myT.supportsTinyIntAsBool, "MySQL supportsTinyIntAsBool");
  check(myT.supportsZeroFillModifier, "MySQL supportsZeroFillModifier");
  check(myT.maxDecimalPrecision == 65, "MySQL maxDecimalPrecision == 65");
  check(myT.maxDecimalScale == 30, "MySQL maxDecimalScale == 30");
  check(myT.defaultDecimalPrecision == 10, "MySQL defaultDecimalPrecision == 10");
  check(!myT.preservesFixedLengthOnCast, "MySQL !preservesFixedLengthOnCast");

  check(myC.supportsLimitOffset, "MySQL supportsLimitOffset");
  check(myC.supportsIfNull, "MySQL supportsIfNull");
  check(myC.supportsNowFunc, "MySQL supportsNowFunc");
  check(myC.supportsAutoIncrement, "MySQL supportsAutoIncrement");
  check(myC.supportsOnDuplicateKey, "MySQL supportsOnDuplicateKey");
  check(myC.supportsNullSafeEqualOp, "MySQL supportsNullSafeEqualOp");
  check(!myC.supportsReturning, "MySQL !supportsReturning");
  check(myC.quoteStyle == IdentifierQuoteStyle::Backtick, "MySQL backtick");
  check(myC.concatOperator.empty(), "MySQL concatOperator empty");

  check(myP.supportsBacktickIdent, "MySQL supportsBacktickIdent");
  check(!myP.supportsPipeConcat, "MySQL !supportsPipeConcat");
  check(myP.supportsAtLocalVars, "MySQL supportsAtLocalVars");
  check(myP.supportsColonAssign, "MySQL supportsColonAssign");
  check(myP.supportsMySqlIndexHints, "MySQL supportsMySqlIndexHints");

  // MariaDB
  const auto mdT = dialectTypeTraits(Dialect::MariaDB);
  const auto mdC = dialectConversionTraits(Dialect::MariaDB);
  const auto mdP = dialectParserTraits(Dialect::MariaDB);
  check(mdT.maxDecimalScale == 38, "MariaDB maxDecimalScale == 38");
  check(mdC.supportsReturning, "MariaDB supportsReturning");
  check(mdC.supportsSequenceNextval, "MariaDB supportsSequenceNextval");
  check(mdC.supportsNvl, "MariaDB supportsNvl");
  check(!mdP.supportsColonAssign, "MariaDB !supportsColonAssign");

  // OceanBase (MySQL mode & Oracle mode)
  const auto obC = dialectConversionTraits(Dialect::OceanBase);
  const auto obP = dialectParserTraits(Dialect::OceanBase);
  check(obC.supportsOnDuplicateKey && obC.supportsAutoIncrement, "OceanBase MySQL upsert/auto_inc");
  check(obP.supportsBacktickIdent && obP.supportsLateral, "OceanBase MySQL backtick/lateral");

  const DialectProfile obOra{Dialect::Oracle, SqlExtension::OceanBaseOracle};
  const auto obOraT = dialectTypeTraits(obOra);
  const auto obOraC = dialectConversionTraits(obOra);
  const auto obOraP = dialectParserTraits(obOra);
  check(obOraT.emptyStringIsNull && obOraT.supportsOracleNumber, "OceanBase Oracle type traits");
  check(obOraC.supportsDualFrom && obOraC.supportsNvl && obOraC.supportsSysdate, "OceanBase Oracle conversion traits");
  check(obOraP.supportsOracleOuterJoinPlus && obOraP.supportsConnectBy, "OceanBase Oracle parser traits");

  // TiDB
  const auto tdT = dialectTypeTraits(Dialect::TiDB);
  const auto tdP = dialectParserTraits(Dialect::TiDB);
  check(!tdT.supportsInt248Aliases, "TiDB !supportsInt248Aliases");
  check(tdT.supportsUnsignedIntegers && tdT.supportsTinyIntAsBool, "TiDB unsigned/tinyint");
  check(tdP.supportsBacktickIdent && !tdP.supportsLateral && !tdP.supportsColonAssign, "TiDB parser traits");
}

void testOracleAndDameng() {
  const auto tt = dialectTypeTraits(Dialect::Oracle);
  const auto ct = dialectConversionTraits(Dialect::Oracle);
  const auto pt = dialectParserTraits(Dialect::Oracle);

  check(tt.emptyStringIsNull, "Oracle emptyStringIsNull");
  check(!tt.concatPropagatesNull, "Oracle !concatPropagatesNull");
  check(tt.supportsOracleNumber, "Oracle supportsOracleNumber");
  check(tt.supportsNvarchar, "Oracle supportsNvarchar");
  check(tt.dateIsTimestamp, "Oracle dateIsTimestamp");
  check(tt.acceptsOracleStarPrecision, "Oracle acceptsOracleStarPrecision");
  check(tt.minDecimalScale == -84 && tt.maxDecimalScale == 127, "Oracle scale range");
  check(tt.maxTimestampPrecision == 9, "Oracle maxTimestampPrecision == 9");
  check(tt.maxCharLength == 2000 && tt.maxVarCharLength == 32767, "Oracle char/varchar limits");

  check(!ct.supportsLimitOffset, "Oracle !supportsLimitOffset");
  check(ct.supportsFetchFirst, "Oracle supportsFetchFirst");
  check(ct.supportsDualFrom, "Oracle supportsDualFrom");
  check(ct.supportsNvl, "Oracle supportsNvl");
  check(ct.supportsSysdate, "Oracle supportsSysdate");
  check(ct.supportsReturningInto, "Oracle supportsReturningInto");
  check(ct.supportsSlashBlockTerminator, "Oracle supportsSlashBlockTerminator");
  check(ct.boolTrueLiteral == "1" && ct.boolFalseLiteral == "0", "Oracle bool literals 1/0");

  check(pt.supportsOracleOuterJoinPlus, "Oracle supportsOracleOuterJoinPlus");
  check(pt.supportsConnectBy, "Oracle supportsConnectBy");
  check(pt.supportsReturningInto, "Oracle supportsReturningInto");
  check(pt.supportsDualTable, "Oracle supportsDualTable");
  check(!pt.supportsAsOnDerivedTable, "Oracle !supportsAsOnDerivedTable");

  // Dameng
  const DialectProfile dameng{Dialect::Oracle, SqlExtension::Dameng};
  const auto dmT = dialectTypeTraits(dameng);
  const auto dmC = dialectConversionTraits(dameng);
  const auto dmP = dialectParserTraits(dameng);
  check(dmT.emptyStringIsNull && dmT.supportsOracleNumber && dmT.dateIsTimestamp, "Dameng type traits");
  check(dmC.supportsLimitOffset && dmC.supportsFetchFirst && dmC.supportsIfNull && dmC.supportsNvl,
        "Dameng supports LIMIT/FETCH/IFNULL/NVL");
  check(dmP.supportsOracleOuterJoinPlus && dmP.supportsConnectBy && dmP.supportsReturningInto,
        "Dameng parser traits");
}

void testSqlServerAndSqlite() {
  const auto msT = dialectTypeTraits(Dialect::SQLServer);
  const auto msC = dialectConversionTraits(Dialect::SQLServer);
  const auto msP = dialectParserTraits(Dialect::SQLServer);

  check(msT.tinyIntIsUnsigned, "SQLServer tinyIntIsUnsigned");
  check(msT.supportsMoneyType, "SQLServer supportsMoneyType");
  check(msT.supportsNvarchar && msT.supportsVarCharMax, "SQLServer nvarchar/max");
  check(msT.bitIsUnsignedOneBitInt && msT.timestampIsRowversion, "SQLServer bit/rowversion");
  check(msT.defaultDecimalPrecision == 18 && msT.maxTimestampPrecision == 7, "SQLServer precision");
  check(msT.maxNCharLength == 4000 && msT.maxCharLength == 8000, "SQLServer char limits");

  check(msC.supportsTopClause && msC.supportsFetchFirst && !msC.supportsLimitOffset, "SQLServer pagination");
  check(msC.supportsIsNullFunc && msC.supportsLenFunc, "SQLServer ISNULL/LEN");
  check(msC.supportsBatchGoSeparator, "SQLServer batch GO");
  check(msC.maxCoalesceArgs == 254, "SQLServer maxCoalesceArgs == 254");
  check(msC.quoteStyle == IdentifierQuoteStyle::Bracket, "SQLServer bracket quote");
  check(msC.concatOperator == "+", "SQLServer concat +");

  check(msP.supportsBracketIdent && !msP.supportsBacktickIdent && !msP.supportsPipeConcat, "SQLServer lex");
  check(msP.supportsTopPercent && msP.supportsTableHints && msP.supportsAtLocalVars &&
        msP.supportsHashTempTables && msP.supportsSqlServerOutputClause && msP.supportsApplyOperator,
        "SQLServer parser features");

  const auto sqT = dialectTypeTraits(Dialect::SQLite);
  const auto sqC = dialectConversionTraits(Dialect::SQLite);
  const auto sqP = dialectParserTraits(Dialect::SQLite);
  check(sqT.sqliteAffinityTyping && !sqT.strictBooleanType, "SQLite affinity typing");
  check(sqC.supportsLimitOffset && sqC.supportsIfNull && sqC.supportsOnConflict &&
        sqC.supportsReturning && sqC.supportsSqliteMaintenance, "SQLite conversion traits");
  check(sqP.supportsBracketIdent && sqP.supportsBacktickIdent && sqP.supportsGlobOperator &&
        sqP.supportsSqliteLooseKeywords, "SQLite parser traits");
}

void testAnalyticalAndEnterpriseDialects() {
  // ClickHouse
  const DialectProfile ch{Dialect::MySQL, SqlExtension::ClickHouse};
  const auto chT = dialectTypeTraits(ch);
  const auto chC = dialectConversionTraits(ch);
  const auto chP = dialectParserTraits(ch);
  check(chT.strictBooleanType && chT.supportsUnsignedIntegers && !chT.supportsTinyIntAsBool &&
        chT.supportsTypedArrays && chT.supportsStringTypeAlias, "ClickHouse type traits");
  check(chC.supportsLimitOffset && !chC.supportsFetchFirst && !chC.supportsOnDuplicateKey &&
        chC.supportsQualify && !chC.supportsReturning, "ClickHouse conversion traits");
  check(chP.supportsPrewhere && chP.supportsSettingsClause && chP.supportsQualifyClause &&
        chP.supportsDoubleColonCast && chP.supportsArraySubscript && chP.supportsStructLiteral &&
        !chP.supportsNullSafeEqualOp, "ClickHouse parser traits");

  // DuckDB
  const DialectProfile duck{Dialect::PostgreSQL, SqlExtension::DuckDb};
  const auto dkT = dialectTypeTraits(duck);
  const auto dkC = dialectConversionTraits(duck);
  const auto dkP = dialectParserTraits(duck);
  check(dkT.strictBooleanType && dkT.supportsUnsignedIntegers && dkT.supportsTypedArrays &&
        !dkT.supportsPgSerial && dkT.integerDivisionIsFloat, "DuckDB type traits");
  check(dkC.supportsLimitOffset && dkC.supportsQualify && dkC.supportsOnConflict &&
        dkC.supportsReturning && dkC.supportsGenerateSeries, "DuckDB conversion traits");
  check(dkP.supportsDollarQuotes && dkP.supportsDoubleColonCast && dkP.supportsQualifyClause &&
        dkP.supportsTrailingComma && dkP.supportsArraySubscript && dkP.supportsStructLiteral,
        "DuckDB parser traits");

  // Snowflake
  const auto sfT = dialectTypeTraits(Dialect::Snowflake);
  const auto sfC = dialectConversionTraits(Dialect::Snowflake);
  const auto sfP = dialectParserTraits(Dialect::Snowflake);
  check(sfT.strictBooleanType && sfT.supportsTypedArrays && !sfT.supportsOracleNumber &&
        sfT.integerDivisionIsFloat, "Snowflake type traits");
  check(sfC.supportsLimitOffset && sfC.supportsQualify, "Snowflake LIMIT/QUALIFY");
  check(sfP.supportsDollarQuotes && sfP.supportsDoubleColonCast && sfP.supportsQualifyClause &&
        sfP.supportsIlike && sfP.supportsStructLiteral, "Snowflake parser traits");

  // Trino
  const auto trT = dialectTypeTraits(Dialect::Trino);
  const auto trC = dialectConversionTraits(Dialect::Trino);
  const auto trP = dialectParserTraits(Dialect::Trino);
  check(trT.strictBooleanType && trT.supportsTypedArrays && !trT.supportsNvarchar, "Trino type traits");
  check(trC.supportsLimitOffset && trC.supportsFetchFirst && !trC.supportsQualify, "Trino conversion traits");
  check(trP.supportsIlike && trP.supportsArraySubscript && trP.supportsStructLiteral, "Trino parser traits");

  // DB2
  const auto dbT = dialectTypeTraits(Dialect::Db2);
  const auto dbC = dialectConversionTraits(Dialect::Db2);
  const auto dbP = dialectParserTraits(Dialect::Db2);
  check(dbT.supportsDecfloat && dbT.defaultDecimalPrecision == 5 &&
        dbT.maxDecimalPrecision == 31 && dbT.maxTimestampPrecision == 12, "DB2 type traits");
  check(dbC.supportsFetchFirst && dbC.supportsDualFrom && dbC.supportsSequenceNextval, "DB2 conversion traits");
  check(dbP.supportsPipeConcat && dbP.supportsDualTable, "DB2 parser traits");
}

void testAllDialectsRegistryParity() {
  const auto &reg = DialectRegistry::instance();
  const int count = static_cast<int>(Dialect::Count);
  check(count >= 50, "All 50+ dialects present in Dialect enum");
  for (int i = 0; i < count; ++i) {
    const auto d = static_cast<Dialect>(i);
    const DialectProfile p{d, SqlExtension::None};
    const auto desc = dialectDescriptor(p);
    const auto ct = dialectConversionTraits(p);
    const auto pt = dialectParserTraits(p);
    const auto tt = dialectTypeTraits(p);

    check(ct.quoteStyle == desc.quoteStyle, "quoteStyle matches descriptor");
    check(ct.supportsQualify == desc.supportsQualify, "supportsQualify matches descriptor");
    check(ct.supportsReturning == desc.supportsReturning, "supportsReturning matches descriptor");
    check(ct.supportsOnConflict == desc.supportsOnConflict, "supportsOnConflict matches descriptor");
    check(ct.supportsOnDuplicateKey == desc.supportsOnDuplicateKey, "supportsOnDuplicateKey matches descriptor");
    check(pt.supportsQualifyClause == desc.supportsQualify, "parser qualify matches descriptor");
    check(pt.supportsReturning == desc.supportsReturning, "parser returning matches descriptor");
    check(tt.maxDecimalPrecision >= 1, "maxDecimalPrecision positive");
    check(tt.maxTimestampPrecision >= 6, "maxTimestampPrecision >= 6");

    check(reg.typeTraits(d).maxDecimalPrecision == tt.maxDecimalPrecision, "registry typeTraits parity");
    check(reg.conversionTraits(d).quoteStyle == ct.quoteStyle, "registry conversionTraits parity");
    check(reg.parserTraits(d).supportsPipeConcat == pt.supportsPipeConcat, "registry parserTraits parity");
  }
}

} // namespace

int main() {
  testPostgres();
  testMySqlFamily();
  testOracleAndDameng();
  testSqlServerAndSqlite();
  testAnalyticalAndEnterpriseDialects();
  testAllDialectsRegistryParity();

  if (gFailures != 0) {
    std::cerr << gFailures << " check(s) failed.\n";
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
