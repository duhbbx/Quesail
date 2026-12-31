#include "dialect_manifest_builders.hpp"
#include "quesail/sql/compiler/dialect_builtin_manifest.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"

namespace quesail::sql::compiler {
namespace {

bool isOracleCompatibleExt(SqlExtension ext) noexcept {
  return ext == SqlExtension::Dameng || ext == SqlExtension::OceanBaseOracle ||
         ext == SqlExtension::YashanDb || ext == SqlExtension::SunDb ||
         ext == SqlExtension::XuguDb;
}

bool isPostgresCompatibleExt(SqlExtension ext) noexcept {
  return ext == SqlExtension::CockroachDb || ext == SqlExtension::YugabyteDb ||
         ext == SqlExtension::OpenGauss || ext == SqlExtension::PolarDbPostgres ||
         ext == SqlExtension::TimescaleDb || ext == SqlExtension::Greenplum ||
         ext == SqlExtension::Cloudberry || ext == SqlExtension::RisingWave ||
         ext == SqlExtension::Materialize || ext == SqlExtension::OpenTenBase ||
         ext == SqlExtension::GBase8c || ext == SqlExtension::Doltgres ||
         ext == SqlExtension::IvorySql || ext == SqlExtension::Vastbase ||
         ext == SqlExtension::HighGo || ext == SqlExtension::Hologres ||
         ext == SqlExtension::CrateDb || ext == SqlExtension::AlloyDb ||
         ext == SqlExtension::Yellowbrick || ext == SqlExtension::AuroraDsql ||
         ext == SqlExtension::EdbAdvancedServer || ext == SqlExtension::Oscar;
}

void applyTypeFamilyDefaults(DialectTypeTraits &t, const DialectSpec &spec) noexcept {
  const Dialect d = spec.profile.dialect;
  t.emptyStringIsNull = spec.emptyStringIsNull;
  t.supportsInt248Aliases =
      d != Dialect::TiDB && d != Dialect::Databend && d != Dialect::Informix;

  switch (spec.family) {
  case DialectFamily::Postgres:
    t.strictBooleanType = true;
    t.supportsTypedArrays = true;
    t.supportsMoneyType = true;
    t.supportsPgSerial = true;
    t.supportsIntervalType = true;
    t.rejectsFloatPrecision = true;
    t.charLengthInCharacters = true;
    t.maxDecimalPrecision = 1000;
    t.minDecimalScale = -1000;
    t.maxDecimalScale = 1000;
    t.maxTimestampPrecision = 6;
    t.maxCharLength = 10485760;
    t.maxVarCharLength = 10485760;
    break;
  case DialectFamily::MySql:
    t.supportsUnsignedIntegers = true;
    t.supportsTinyIntAsBool = true;
    t.supportsZeroFillModifier = true;
    t.supportsNvarchar = true;
    t.resetsDecimalParamsOnCast = true;
    t.charLengthInCharacters = true;
    t.preservesFixedLengthOnCast = false;
    t.defaultDecimalPrecision = 10;
    t.maxDecimalPrecision = 65;
    t.maxDecimalScale = (d == Dialect::MariaDB) ? 38 : 30;
    t.maxTimestampPrecision = 6;
    break;
  case DialectFamily::Oracle:
    t.emptyStringIsNull = true;
    t.concatPropagatesNull = false;
    t.supportsOracleNumber = true;
    t.supportsNvarchar = true;
    t.supportsIntervalType = true;
    t.dateIsTimestamp = true;
    t.acceptsOracleStarPrecision = true;
    t.defaultDecimalPrecision = 38;
    t.maxDecimalPrecision = 38;
    t.minDecimalScale = -84;
    t.maxDecimalScale = 127;
    t.maxTimestampPrecision = 9;
    t.maxCharLength = 2000;
    t.maxVarCharLength = 32767;
    break;
  case DialectFamily::SqlServer:
    t.tinyIntIsUnsigned = true;
    t.supportsMoneyType = true;
    t.supportsNvarchar = true;
    t.supportsVarCharMax = true;
    t.bitIsUnsignedOneBitInt = true;
    t.timestampIsRowversion = true;
    t.supportsSmallDatetime = true;
    t.resetsDecimalParamsOnCast = true;
    t.rejectsFloatPrecision = true;
    t.defaultDecimalPrecision = 18;
    t.maxDecimalPrecision = 38;
    t.maxTimestampPrecision = 7;
    t.maxCharLength = 8000;
    t.maxVarCharLength = 8000;
    t.maxNCharLength = 4000;
    break;
  case DialectFamily::Sqlite:
    t.sqliteAffinityTyping = true;
    break;
  case DialectFamily::Db2:
    t.supportsNvarchar = true;
    t.supportsDecfloat = true;
    t.defaultDecimalPrecision = 5;
    t.maxDecimalPrecision = 31;
    t.maxTimestampPrecision = 12;
    break;
  case DialectFamily::Firebird:
    t.supportsTypedArrays = true;
    t.supportsDecfloat = true;
    t.rejectsFloatPrecision = true;
    t.defaultDecimalPrecision = 9;
    t.maxDecimalPrecision = 38;
    break;
  case DialectFamily::Warehouse:
    t.strictBooleanType = true;
    t.supportsTypedArrays = true;
    t.supportsStringTypeAlias = (d == Dialect::SparkSql || d == Dialect::Flink);
    break;
  case DialectFamily::Lakehouse:
    t.strictBooleanType = true;
    t.supportsStringTypeAlias = true;
    break;
  case DialectFamily::TimeSeries:
    t.supportsStringTypeAlias =
        (d == Dialect::QuestDb || d == Dialect::CnosDb ||
         d == Dialect::IoTDbTable || d == Dialect::IoTDbTree);
    break;
  case DialectFamily::EmbeddedJava:
    if (d == Dialect::HsqlDb) {
      t.strictBooleanType = true;
      t.usesZeroDefaultTimestampPrecision = true;
      t.maxTimestampPrecision = 9;
    }
    break;
  case DialectFamily::Mpp:
  case DialectFamily::InterSystems:
  case DialectFamily::Other:
    break;
  }

  // Exact match for opaque Oracle/legacy TINYINT classification in types.cpp.
  t.supportsOpaqueOracleTinyInt =
      !spec.isFamily(DialectFamily::MySql) && !spec.isFamily(DialectFamily::SqlServer) &&
      !spec.isFamily(DialectFamily::Lakehouse) && d != Dialect::H2 &&
      d != Dialect::Trino && d != Dialect::Snowflake && d != Dialect::Kylin &&
      d != Dialect::SapHana && d != Dialect::Phoenix && d != Dialect::VoltDb;
}

void applyTypeOverrides(DialectTypeTraits &t, const DialectSpec &spec) noexcept {
  const Dialect d = spec.profile.dialect;
  const SqlExtension ext = spec.profile.extension;

  switch (d) {
  case Dialect::H2:
    t.strictBooleanType = true;
    t.supportsNvarchar = true;
    t.supportsIntervalType = true;
    t.supportsTypedArrays = true;
    t.usesUtf16CharLength = true;
    t.usesZeroDefaultTimestampPrecision = true;
    t.maxTimestampPrecision = 9;
    break;
  case Dialect::Trino:
    t.strictBooleanType = true;
    t.supportsTypedArrays = true;
    t.supportsIntervalType = false;
    t.supportsNvarchar = false;
    break;
  case Dialect::Snowflake:
    t.strictBooleanType = true;
    t.supportsTypedArrays = true;
    t.supportsIntervalType = false;
    t.supportsOracleNumber = false;
    t.integerDivisionIsFloat = true;
    break;
  case Dialect::Informix:
    t.supportsPgSerial = true;
    break;
  case Dialect::Cassandra:
    t.supportsTypedArrays = true;
    break;
  case Dialect::KsqlDb:
    t.supportsTypedArrays = true;
    break;
  default:
    break;
  }

  if (d == Dialect::PostgreSQL && ext == SqlExtension::DuckDb) {
    t.strictBooleanType = true;
    t.supportsUnsignedIntegers = true;
    t.supportsTypedArrays = true;
    t.supportsPgSerial = false;
    t.integerDivisionIsFloat = true;
  } else if (d == Dialect::PostgreSQL && isPostgresCompatibleExt(ext)) {
    t.strictBooleanType = true;
    if (ext == SqlExtension::CockroachDb) t.supportsMoneyType = false;
  } else if (d == Dialect::MySQL && ext == SqlExtension::ClickHouse) {
    t.strictBooleanType = true;
    t.supportsUnsignedIntegers = true;
    t.supportsTinyIntAsBool = false;
    t.supportsTypedArrays = true;
    t.supportsStringTypeAlias = true;
    t.supportsZeroFillModifier = false;
    t.resetsDecimalParamsOnCast = false;
    t.preservesFixedLengthOnCast = true;
  } else if (d == Dialect::MySQL && isOlapExtension(ext)) {
    t.supportsTypedArrays = true;
    t.supportsStringTypeAlias = true;
  } else if (d == Dialect::Oracle && isOracleCompatibleExt(ext)) {
    t.supportsOracleNumber = true;
    t.emptyStringIsNull = true;
    t.concatPropagatesNull = false;
    t.dateIsTimestamp = true;
  }

  t.hasPinotSchemaTypes = (d == Dialect::Pinot);
  t.hasKsqlDbTypes = (d == Dialect::KsqlDb);
  t.hasVoltDbTypes = (d == Dialect::VoltDb);
  t.hasYdbTypes = (d == Dialect::Ydb);
  t.hasFirebirdTypeExtensions = (d == Dialect::Firebird);
  t.hasCubridCollections = (d == Dialect::Cubrid);
  t.hasGoogleSqlTypeSystem = (d == Dialect::GoogleSql);
  t.supportsDorisStructExtension = (d == Dialect::MySQL);
  t.hasH2TypeSystem = (d == Dialect::H2);
  t.hasDerbyTypeRules = (d == Dialect::Derby);
  t.hasAccessTypeRules = (d == Dialect::Access);
  t.hasTiDbTypeRules = (d == Dialect::TiDB);
  t.hasMySqlCoreCastRules = (d == Dialect::MySQL || d == Dialect::TiDB);
  t.hasMariaDbTypeSystem = (d == Dialect::MariaDB);
  t.hasSnowflakeTypeSystem = (d == Dialect::Snowflake);
  t.hasCassandraTypeRules = (d == Dialect::Cassandra);
  t.hasFlinkTimestampTypes = (d == Dialect::Flink);
  t.hasQuestDbTypeSystem = (d == Dialect::QuestDb);
  t.hasIoTDbIntAliases = (d == Dialect::IoTDbTable || d == Dialect::IoTDbTree);
  t.hasCnosDbBigintAlias = (d == Dialect::CnosDb);
  t.hasInformixSerialTypes = (d == Dialect::Informix);
  t.hasSapHanaSecondDate = (d == Dialect::SapHana);
  t.hasPhoenixTypeRules = (d == Dialect::Phoenix);
  t.hasDatabendTypeRules = (d == Dialect::Databend);
  t.hasDremioVariantType = (d == Dialect::Dremio);
  t.hasDb2Decfloat = (d == Dialect::Db2);
  t.hasTrinoTypeSystem = (d == Dialect::Trino);
  t.hasSparkSqlTypeSystem = (d == Dialect::SparkSql);
  t.hasNetezzaTypeRules = (d == Dialect::Netezza);
  t.hasHsqlDbTypeRules = (d == Dialect::HsqlDb);
  t.hasDrillTypeRules = (d == Dialect::Drill);
  t.hasTdengineKeywordArgs = (d == Dialect::Tdengine);
  t.hasInfluxDb3Gapfill = (d == Dialect::InfluxDb3);
  t.hasTeradataKeywordArgs = (d == Dialect::Teradata);
  t.preservesTypedLiteralSqlType =
      (d == Dialect::Ydb || spec.isFamily(DialectFamily::Db2) ||
       d == Dialect::Netezza || d == Dialect::HsqlDb);
  t.allowsEmptyEscapeString =
      (t.supportsOracleNumber || spec.isFamily(DialectFamily::Postgres) || d == Dialect::TiDB);
  t.usesByteLengthEscape = (d == Dialect::TiDB);
  t.supportsMySqlNativeJson = (d == Dialect::MySQL);
  t.allowsMySqlJsonOps = (d == Dialect::MySQL || d == Dialect::TiDB);
  t.isMySqlOrMariaDb = (d == Dialect::MySQL || d == Dialect::MariaDB);
  t.supportsMySqlWindowArgChecks =
      (d == Dialect::MySQL || d == Dialect::MariaDB || d == Dialect::TiDB);
  t.requiresPositiveNthValue = (d != Dialect::MariaDB);
  t.forbidsNullNtile = (d == Dialect::MariaDB);
  t.forbidsNullNthValue = (d == Dialect::MySQL);
  t.supportsNvlAndNvl2 = (t.usesUtf16CharLength || d == Dialect::MariaDB);
  t.supportsDynamicNow = (d == Dialect::TiDB);
  t.hasTypedRowOrStructLiterals = (d == Dialect::Trino || d == Dialect::GoogleSql);
  t.isTimesTenFamily = quesail::sql::compiler::isTimesTenFamily(ext);
  t.isFireboltFamily = quesail::sql::compiler::isFireboltFamily(ext);
}

void applyConversionFamilyDefaults(DialectConversionTraits &c, const DialectSpec &spec) noexcept {
  const Dialect d = spec.profile.dialect;
  c.quoteStyle = spec.quoteStyle;
  c.supportsQualify = spec.supportsQualify;
  c.supportsReturning = spec.supportsReturning;
  c.supportsOnConflict = spec.supportsOnConflict;
  c.supportsOnDuplicateKey = spec.supportsOnDuplicateKey;
  c.supportsSequenceObject = spec.supportsSequenceObject;
  c.supportsCreateSequenceIfNotExists = spec.supportsCreateSequenceIfNotExists;
  c.sequenceNoCacheSpelling = spec.sequenceNoCacheSpelling;
  c.supportsDeleteUsing = spec.supportsDeleteUsing;
  c.supportsDeleteMultiFrom = spec.supportsDeleteMultiFrom;
  c.supportsDistinctFrom = spec.distinctFromSupported;
  c.emptyStringIsNull = spec.emptyStringIsNull;
  c.supportsRecursiveWith = spec.supportsRecursiveKeyword;
  c.supportsValueConstructor = spec.supportsNativeValues;

  switch (spec.family) {
  case DialectFamily::Postgres:
    c.supportsLimitOffset = true;
    c.supportsFetchFirst = true;
    c.supportsIdentityColumn = true;
    c.supportsSequenceNextval = true;
    c.supportsNowFunc = true;
    c.supportsGenerateSeries = true;
    c.concatOperator = "||";
    break;
  case DialectFamily::MySql:
    c.supportsLimitOffset = true;
    c.supportsDualFrom = true;
    c.supportsIfNull = true;
    c.supportsNowFunc = true;
    c.supportsAutoIncrement = true;
    c.supportsNullSafeEqualOp = true;
    c.concatOperator = "";
    if (d == Dialect::MariaDB) {
      c.supportsSequenceNextval = true;
      c.supportsNvl = true;
    }
    break;
  case DialectFamily::Oracle:
    c.supportsFetchFirst = true;
    c.supportsDualFrom = true;
    c.supportsNvl = true;
    c.supportsSysdate = true;
    c.supportsIdentityColumn = true;
    c.supportsSequenceNextval = true;
    c.supportsReturningInto = true;
    c.supportsSlashBlockTerminator = true;
    c.concatOperator = "||";
    c.boolTrueLiteral = "1";
    c.boolFalseLiteral = "0";
    break;
  case DialectFamily::SqlServer:
    c.supportsTopClause = true;
    c.supportsFetchFirst = true;
    c.supportsIsNullFunc = true;
    c.supportsLenFunc = true;
    c.supportsIdentityColumn = true;
    c.supportsSequenceNextval = true;
    c.supportsBatchGoSeparator = true;
    c.concatOperator = "+";
    c.boolTrueLiteral = "1";
    c.boolFalseLiteral = "0";
    c.maxCoalesceArgs = 254;
    break;
  case DialectFamily::Sqlite:
    c.supportsLimitOffset = true;
    c.supportsIfNull = true;
    c.supportsAutoIncrement = true;
    c.supportsSqliteMaintenance = true;
    c.concatOperator = "||";
    break;
  case DialectFamily::Db2:
    c.supportsFetchFirst = true;
    c.supportsDualFrom = true;
    c.supportsIdentityColumn = true;
    c.supportsSequenceNextval = true;
    c.concatOperator = "||";
    break;
  case DialectFamily::Firebird:
    c.supportsFetchFirst = true;
    c.supportsDualFrom = true;
    c.supportsIdentityColumn = true;
    c.supportsReturningInto = true;
    c.concatOperator = "||";
    break;
  case DialectFamily::Warehouse:
    c.supportsLimitOffset = true;
    c.supportsIfNull = true;
    c.supportsNowFunc = (d == Dialect::SparkSql || d == Dialect::Flink);
    c.concatOperator = "||";
    break;
  case DialectFamily::Lakehouse:
    c.supportsLimitOffset = true;
    c.supportsIfNull = (d == Dialect::Databend);
    c.supportsNowFunc = true;
    c.concatOperator = "||";
    break;
  case DialectFamily::Mpp:
    c.supportsLimitOffset = (d == Dialect::Vertica || d == Dialect::Netezza);
    c.supportsTopClause = (d == Dialect::Teradata);
    c.supportsFetchFirst = true;
    c.supportsNvl = (d == Dialect::Vertica || d == Dialect::Netezza);
    c.concatOperator = "||";
    break;
  case DialectFamily::TimeSeries:
    c.supportsLimitOffset = true;
    c.concatOperator = "||";
    break;
  case DialectFamily::EmbeddedJava:
    c.supportsLimitOffset = (d == Dialect::HsqlDb);
    c.supportsFetchFirst = true;
    c.supportsIdentityColumn = true;
    c.supportsSequenceNextval = true;
    c.concatOperator = "||";
    break;
  case DialectFamily::InterSystems:
    c.supportsTopClause = true;
    c.concatOperator = "||";
    break;
  case DialectFamily::Other:
    c.supportsLimitOffset = (d == Dialect::H2 || d == Dialect::Trino || d == Dialect::Snowflake ||
                             d == Dialect::Cubrid || d == Dialect::MonetDb || d == Dialect::Ydb ||
                             d == Dialect::Drill || d == Dialect::Druid || d == Dialect::Pinot ||
                             d == Dialect::Phoenix || d == Dialect::SapHana || d == Dialect::Kylin ||
                             d == Dialect::Ignite2 || d == Dialect::Ignite3 ||
                             d == Dialect::CouchbaseSql || d == Dialect::Cassandra);
    c.supportsFetchFirst = (d == Dialect::H2 || d == Dialect::Trino || d == Dialect::Snowflake ||
                            d == Dialect::SapHana || d == Dialect::Informix);
    c.supportsTopClause = (d == Dialect::Access || d == Dialect::SqlAnywhere || d == Dialect::Informix);
    c.supportsDualFrom = (d == Dialect::H2 || d == Dialect::Snowflake || d == Dialect::SapHana ||
                          d == Dialect::Cubrid);
    c.supportsIfNull = (d == Dialect::H2 || d == Dialect::Snowflake || d == Dialect::Cubrid ||
                        d == Dialect::SapHana);
    c.supportsNvl = (d == Dialect::H2 || d == Dialect::Snowflake || d == Dialect::Informix ||
                     d == Dialect::Cubrid);
    c.supportsNowFunc = (d == Dialect::H2 || d == Dialect::Trino || d == Dialect::Snowflake ||
                         d == Dialect::Cubrid || d == Dialect::SapHana);
    c.supportsAutoIncrement = (d == Dialect::H2 || d == Dialect::Cubrid || d == Dialect::Access);
    c.supportsIdentityColumn = (d == Dialect::H2 || d == Dialect::Snowflake || d == Dialect::SapHana ||
                                d == Dialect::SqlAnywhere);
    c.supportsSequenceNextval = (d == Dialect::H2 || d == Dialect::Snowflake || d == Dialect::SapHana ||
                                 d == Dialect::Cubrid);
    c.supportsBatchGoSeparator = (d == Dialect::SqlAnywhere);
    c.concatOperator = (d == Dialect::Access || d == Dialect::SqlAnywhere) ? "+" : "||";
    break;
  }
}

void applyConversionOverrides(DialectConversionTraits &c, const DialectSpec &spec) noexcept {
  const Dialect d = spec.profile.dialect;
  const SqlExtension ext = spec.profile.extension;

  if (d == Dialect::PostgreSQL && ext == SqlExtension::DuckDb) {
    c.supportsLimitOffset = true;
    c.supportsFetchFirst = true;
    c.supportsIfNull = true;
    c.supportsOnConflict = true;
    c.supportsReturning = true;
    c.supportsQualify = true;
    c.supportsGenerateSeries = true;
  } else if (d == Dialect::MySQL && ext == SqlExtension::ClickHouse) {
    c.supportsLimitOffset = true;
    c.supportsFetchFirst = false;
    c.supportsIfNull = true;
    c.supportsNowFunc = true;
    c.supportsAutoIncrement = false;
    c.supportsOnDuplicateKey = false;
    c.supportsNullSafeEqualOp = false;
    c.supportsQualify = true;
    c.supportsReturning = false;
    c.concatOperator = "";
  } else if (d == Dialect::Oracle && ext == SqlExtension::Dameng) {
    c.supportsLimitOffset = true;
    c.supportsFetchFirst = true;
    c.supportsDualFrom = true;
    c.supportsNvl = true;
    c.supportsIfNull = true;
    c.supportsSysdate = true;
    c.supportsIdentityColumn = true;
    c.supportsSequenceNextval = true;
    c.supportsReturningInto = true;
    c.emptyStringIsNull = true;
  } else if (d == Dialect::Oracle && ext == SqlExtension::OceanBaseOracle) {
    c.supportsFetchFirst = true;
    c.supportsDualFrom = true;
    c.supportsNvl = true;
    c.supportsSysdate = true;
    c.supportsSequenceNextval = true;
    c.emptyStringIsNull = true;
  } else if (d == Dialect::Snowflake) {
    c.supportsQualify = true;
  } else if (d == Dialect::Trino) {
    c.supportsQualify = false;
  } else if (d == Dialect::MySQL && ext == SqlExtension::None) {
    // Keep MySQL base flags from family defaults.
  }

  c.nullsSortLastUnconditionally = (d == Dialect::Trino);
  c.ascendingNullsFirstHistorical =
      (!spec.nullsSortHighByDefault || spec.isFamily(DialectFamily::Firebird));
  c.supportsExplicitNullOrderingConversion =
      (spec.isFamily(DialectFamily::Postgres) || spec.isFamily(DialectFamily::Oracle) ||
       spec.isFamily(DialectFamily::Sqlite) || spec.isFamily(DialectFamily::Db2) ||
       spec.isFamily(DialectFamily::Firebird) || d == Dialect::Trino);
  c.supportsGroupingSetsConversion =
      (spec.isFamily(DialectFamily::Postgres) || spec.isFamily(DialectFamily::SqlServer) ||
       spec.isFamily(DialectFamily::Oracle));
  c.supportsWindowExclusionConversion =
      (spec.isFamily(DialectFamily::Postgres) || spec.isFamily(DialectFamily::Sqlite));
  c.blocksUnprovedCrossProductCast =
      (spec.isFamily(DialectFamily::Sqlite) || d == Dialect::MariaDB ||
       d == Dialect::OceanBase || d == Dialect::TiDB);
  c.supportsSequenceConversion =
      (spec.isFamily(DialectFamily::Postgres) || spec.isFamily(DialectFamily::Oracle) ||
       spec.isFamily(DialectFamily::SqlServer));
  c.hasNativeNullSafePredicate =
      (spec.isFamily(DialectFamily::MySql) || d == Dialect::PostgreSQL || d == Dialect::SQLite ||
       d == Dialect::SQLServer || d == Dialect::H2 || d == Dialect::Trino ||
       d == Dialect::Firebird);
  c.isClickHouseAnalytics = (d == Dialect::MySQL && ext == SqlExtension::ClickHouse);
  c.isDuckDbAnalytics = (d == Dialect::PostgreSQL && ext == SqlExtension::DuckDb);
  c.supportsDateTruncTarget =
      (spec.isFamily(DialectFamily::Postgres) || c.isDuckDbAnalytics || d == Dialect::TiDB);
  c.supportsMySqlAccountAndReplication = (d == Dialect::MySQL);
  c.supportsMySqlBinlogInspection = (d == Dialect::MySQL);
  c.supportsMySqlIntersectExceptVersionCheck = (d == Dialect::MySQL);
  c.supportsMySqlDelayedTarget = (d != Dialect::MariaDB);
  c.supportsMySqlNullIfAndCoalesceChecks = (d == Dialect::MySQL);
  c.supportsMySqlCharacterConvertNote = (d == Dialect::MySQL);
  c.supportsMySqlDecimalCaseScaleCheck = (d == Dialect::MySQL);
  c.supportsNativeMySqlArrayIndex = (d == Dialect::MySQL);
  c.usesMySqlSignedIntegerCast = (d == Dialect::MySQL);
  c.usesMySqlDefaultVarcharAndDatetime = (d == Dialect::MySQL);
  c.supportsMariaDbSequenceSemantics = (d == Dialect::MariaDB);
  c.supportsMariaDbEmptyTrimBehavior =
      (spec.isFamily(DialectFamily::Oracle) || d == Dialect::MariaDB);
  c.supportsTiDbPartialIndexCheck = (d == Dialect::TiDB);
  c.requiresNativeTrinoExplainAndDdl = (d == Dialect::Trino);
  c.supportsTrinoCrossEngineCheck = (d == Dialect::Trino);
  c.supportsH2AtLocalVersionCheck = (d == Dialect::H2);
  c.supportsH2BooleanTarget =
      (spec.isFamily(DialectFamily::Postgres) || spec.isFamily(DialectFamily::Sqlite) ||
       d == Dialect::H2);
  c.supportsH2TruthTestTarget =
      (spec.isFamily(DialectFamily::Postgres) || d == Dialect::H2 ||
       spec.isFamily(DialectFamily::MySql));
  c.supportsDateLiteralTarget = (d != Dialect::SQLite);
  c.supportsCountFilterToCaseTarget =
      (d == Dialect::MySQL || spec.isFamily(DialectFamily::SqlServer));
  c.supportsDistinctOnOrderNullsNote =
      (spec.isFamily(DialectFamily::SqlServer) || d == Dialect::MySQL);
  c.supportsOracleCompatPackageDdl = (d == Dialect::Oracle);
  c.appendsSlashAfterPackageSpec = (d == Dialect::Oracle);
  c.usesSqlServerLenSemantics = (d == Dialect::SQLServer);
  c.usesYdbAnsiLexerToggle = (d == Dialect::Ydb);
  c.endsPinotRequestBatch = (d == Dialect::Pinot);
}

void applyParserFamilyDefaults(DialectParserTraits &p, const DialectSpec &spec) noexcept {
  const Dialect d = spec.profile.dialect;
  p.supportsIlike = spec.supportsIlike;
  p.supportsRegexp = spec.supportsRegexp;
  p.supportsRlike = spec.supportsRlike;
  p.supportsSimilarTo = spec.supportsSimilarTo;
  p.supportsPrewhere = spec.supportsPrewhere;
  p.supportsQualifyClause = spec.supportsQualify;
  p.supportsSqlJsonValueQuery = spec.supportsSqlJsonValueQuery;
  p.supportsSqliteLooseKeywords = spec.supportsSqliteLooseKeywords;
  p.allowsEmptyIdentifierName = spec.allowsEmptyIdentifierName;
  p.supportsAsOnDerivedTable = spec.supportsAsOnDerivedTable;
  p.supportsDistinctOn = spec.supportsDistinctOn;
  p.supportsLateral = spec.supportsLateral;
  p.supportsRecursiveKeyword = spec.supportsRecursiveKeyword;
  p.supportsCteMaterializedHint = spec.supportsCteMaterializedHint;
  p.supportsOnConflict = spec.supportsOnConflict;
  p.supportsOnDuplicateKey = spec.supportsOnDuplicateKey;
  p.supportsReturning = spec.supportsReturning;
  p.supportsDualTable = spec.requiresDualForTablelessSelect;

  switch (spec.family) {
  case DialectFamily::Postgres:
    p.supportsDollarQuotes = true;
    p.supportsDoubleColonCast = true;
    p.supportsPipeConcat = true;
    p.supportsArraySubscript = true;
    p.supportsSpecialIdentChars = true;
    break;
  case DialectFamily::MySql:
    p.supportsBacktickIdent = true;
    p.supportsPipeConcat = false;
    p.supportsAtLocalVars = true;
    p.supportsNullSafeEqualOp = true;
    p.supportsMySqlIndexHints = true;
    p.supportsDualTable = true;
    p.supportsColonAssign = (d == Dialect::MySQL);
    break;
  case DialectFamily::Oracle:
    p.supportsPipeConcat = true;
    p.supportsOracleOuterJoinPlus = true;
    p.supportsConnectBy = true;
    p.supportsReturningInto = true;
    p.supportsApplyOperator = true;
    p.supportsSpecialIdentChars = true;
    p.supportsDualTable = true;
    break;
  case DialectFamily::SqlServer:
    p.supportsBracketIdent = true;
    p.supportsPipeConcat = false;
    p.supportsTopPercent = true;
    p.supportsTableHints = true;
    p.supportsAtLocalVars = true;
    p.supportsHashTempTables = true;
    p.supportsApplyOperator = true;
    p.supportsBatchGo = true;
    p.supportsSqlServerOutputClause = true;
    p.supportsSpecialIdentChars = true;
    break;
  case DialectFamily::Sqlite:
    p.supportsBracketIdent = true;
    p.supportsBacktickIdent = true;
    p.supportsPipeConcat = true;
    p.supportsGlobOperator = true;
    break;
  case DialectFamily::Db2:
    p.supportsPipeConcat = true;
    p.supportsDualTable = true;
    break;
  case DialectFamily::Firebird:
    p.supportsPipeConcat = true;
    p.supportsReturningInto = true;
    p.supportsArraySubscript = true;
    p.supportsDualTable = true;
    break;
  case DialectFamily::Warehouse:
    p.supportsBacktickIdent = true;
    p.supportsPipeConcat = true;
    p.supportsArraySubscript = true;
    p.supportsStructLiteral = (d == Dialect::GoogleSql || d == Dialect::SparkSql);
    p.supportsTrailingComma = (d == Dialect::GoogleSql);
    break;
  case DialectFamily::Lakehouse:
    p.supportsPipeConcat = true;
    p.supportsArraySubscript = (d == Dialect::Databend || d == Dialect::Impala);
    break;
  case DialectFamily::Mpp:
    p.supportsDoubleColonCast = (d == Dialect::Vertica || d == Dialect::Netezza);
    p.supportsPipeConcat = true;
    p.supportsConnectBy = (d == Dialect::Exasol);
    break;
  case DialectFamily::TimeSeries:
  case DialectFamily::EmbeddedJava:
  case DialectFamily::InterSystems:
    p.supportsPipeConcat = true;
    break;
  case DialectFamily::Other:
    p.supportsBracketIdent = (d == Dialect::Access || d == Dialect::SqlAnywhere);
    p.supportsBacktickIdent = (d == Dialect::Cubrid || d == Dialect::Drill);
    p.supportsDollarQuotes = (d == Dialect::Snowflake);
    p.supportsTrailingComma = (d == Dialect::Snowflake);
    p.supportsDoubleColonCast = (d == Dialect::Snowflake);
    p.supportsPipeConcat = (d != Dialect::Access && d != Dialect::SqlAnywhere);
    p.supportsTopPercent = (d == Dialect::Access || d == Dialect::SqlAnywhere);
    p.supportsAtLocalVars = (d == Dialect::SqlAnywhere);
    p.supportsHashTempTables = (d == Dialect::SqlAnywhere);
    p.supportsBatchGo = (d == Dialect::SqlAnywhere);
    p.supportsApplyOperator = (d == Dialect::SqlAnywhere);
    p.supportsArraySubscript = (d == Dialect::Trino || d == Dialect::Snowflake || d == Dialect::H2);
    p.supportsStructLiteral = (d == Dialect::Trino || d == Dialect::Snowflake);
    p.supportsDualTable = (d == Dialect::H2 || d == Dialect::Snowflake || d == Dialect::Cubrid);
    break;
  }
}

void applyParserOverrides(DialectParserTraits &p, const DialectSpec &spec) noexcept {
  const Dialect d = spec.profile.dialect;
  const SqlExtension ext = spec.profile.extension;

  if (d == Dialect::PostgreSQL && ext == SqlExtension::DuckDb) {
    p.supportsDollarQuotes = true;
    p.supportsDoubleColonCast = true;
    p.supportsQualifyClause = true;
    p.supportsTrailingComma = true;
    p.supportsArraySubscript = true;
    p.supportsStructLiteral = true;
  } else if (d == Dialect::MySQL && ext == SqlExtension::ClickHouse) {
    p.supportsBacktickIdent = true;
    p.supportsPrewhere = true;
    p.supportsSettingsClause = true;
    p.supportsQualifyClause = true;
    p.supportsArraySubscript = true;
    p.supportsStructLiteral = true;
    p.supportsNullSafeEqualOp = false;
    p.supportsReturning = false;
    p.supportsDoubleColonCast = true;
  } else if (d == Dialect::MySQL && isOlapExtension(ext)) {
    p.supportsBacktickIdent = true;
    p.supportsArraySubscript = true;
  } else if (d == Dialect::Oracle && isOracleCompatibleExt(ext)) {
    p.supportsOracleOuterJoinPlus = true;
    p.supportsConnectBy = true;
    p.supportsReturningInto = true;
    p.supportsDualTable = true;
  } else if (ext == SqlExtension::EdbAdvancedServer) {
    p.supportsConnectBy = true;
    p.supportsOracleOuterJoinPlus = true;
  } else if (d == Dialect::PostgreSQL && ext == SqlExtension::BigQuery) {
    p.supportsTrailingComma = true;
    p.supportsStructLiteral = true;
  }

  p.treatsLocalTimeAsIdentInSqlServer = (d == Dialect::SQLServer);
  p.supportsTrinoStarPath = (d == Dialect::Trino);
  p.hasCubridParserRules = (d == Dialect::Cubrid);
  p.supportsMySqlOrMariaDbBinary = (p.supportsColonAssign || d == Dialect::MariaDB);
  p.supportsMySqlOrTiDbOption = (p.supportsColonAssign || d == Dialect::TiDB);
  p.supportsPriorConnectByPrefix = (spec.isFamily(DialectFamily::Oracle) || d == Dialect::Exasol || ext == SqlExtension::EdbAdvancedServer || ext == SqlExtension::OpenGauss);
  p.supportsOpenGaussConnectByPseudoColumns = (ext == SqlExtension::OpenGauss);
  p.hasGoogleSqlParserRules = (d == Dialect::GoogleSql);
  p.hasSparkSqlSignedLiterals = (d == Dialect::SparkSql);
  p.hasH2ParserRules = (d == Dialect::H2);
  p.hasHsqlDbParserRules = (d == Dialect::HsqlDb);
  p.hasMariaDbParserRules = (d == Dialect::MariaDB);
  p.hasTiDbParserRules = (d == Dialect::TiDB);
  p.hasSnowflakeParserRules = (d == Dialect::Snowflake);
  p.hasTrinoParserRules = (d == Dialect::Trino);
  p.hasMonetDbParserRules = (d == Dialect::MonetDb);
  p.hasImpalaStringPath = (d == Dialect::Impala);
  p.hasMySqlCoreOffsetLimit = (d == Dialect::MySQL);
  p.supportsMySqlUnversionedArrayIndex = (d != Dialect::MySQL);
  p.parsesBooleanKeywordLiterals = (d != Dialect::SQLServer);
  p.allowsLagLeadThreeArgs = (d != Dialect::MariaDB);
  p.allowsLagLeadUnboundedArgs = (d == Dialect::OceanBase);
  p.requiresStrictMysqlLikeOrRegExp = (d != Dialect::MariaDB);
  p.allowsMySqlDistinctCountCheck = (d != Dialect::TiDB);
  p.allowsNowPrecision = (d != Dialect::TiDB);
  p.allowsSqliteOrH2BlobLiteral = (spec.isFamily(DialectFamily::Sqlite) || d == Dialect::H2);
  p.allowsFirebirdOrMonetDbHexLiteral =
      (spec.isFamily(DialectFamily::Firebird) || d == Dialect::MonetDb);
  p.allowsRowTupleConstructor =
      (d == Dialect::Trino || d == Dialect::MariaDB || d == Dialect::MySQL || d == Dialect::TiDB || d == Dialect::HsqlDb);
  p.allowsBracketArrayConstructor = (d == Dialect::Trino || d == Dialect::Snowflake || d == Dialect::Flink);
  p.allowsPortableComparisonPredicates =
      (d == Dialect::H2 || spec.isFamily(DialectFamily::Firebird) || d == Dialect::Trino || d == Dialect::Impala);
  p.requiresDerivedTableAlias =
      !spec.isFamily(DialectFamily::Sqlite) && !spec.isFamily(DialectFamily::Oracle) &&
      !spec.isFamily(DialectFamily::Postgres) && d != Dialect::H2 && d != Dialect::Trino &&
      !isWarehouseSql(d) && !isLakehouseSql(d) && d != Dialect::Snowflake &&
      d != Dialect::Kylin && d != Dialect::SapHana && d != Dialect::Phoenix &&
      d != Dialect::QuestDb && d != Dialect::Informix && !isMppSql(d);
  p.supportsMatchRecognize = (d == Dialect::Oracle || d == Dialect::Snowflake || d == Dialect::Trino || d == Dialect::Flink || ext == SqlExtension::DatabricksSql);
  p.allowsUnparenthesizedValuesRow =
      (d == Dialect::Db2 || d == Dialect::Trino || d == Dialect::Derby || d == Dialect::H2 || d == Dialect::SparkSql || d == Dialect::Exasol);
  p.supportsTrailingQualify = (d == Dialect::GoogleSql);
  p.allowsDerivedColumnAliases =
      (d == Dialect::H2 || d == Dialect::Db2 || d == Dialect::Firebird || d == Dialect::Trino || d == Dialect::Flink ||
       d == Dialect::PostgreSQL || d == Dialect::MySQL || d == Dialect::MariaDB || d == Dialect::SQLServer ||
       d == Dialect::Kylin || d == Dialect::Drill || d == Dialect::Druid || d == Dialect::Pinot ||
       d == Dialect::Cubrid || d == Dialect::SparkSql || d == Dialect::Snowflake);
  p.quotedIdentPreservesCase = (d != Dialect::Impala && d != Dialect::IoTDbTable && d != Dialect::VoltDb);
  p.unquotedIdentFoldsUpper =
      (d == Dialect::Oracle || d == Dialect::H2 || d == Dialect::Db2 || d == Dialect::Firebird || d == Dialect::Snowflake ||
       d == Dialect::Kylin || d == Dialect::SapHana || d == Dialect::Phoenix || d == Dialect::Exasol || d == Dialect::KsqlDb ||
       d == Dialect::Netezza || d == Dialect::VoltDb || isIgniteSql(d) || isEmbeddedJavaSql(d));
  p.unquotedIdentFoldsLower =
      (d == Dialect::PostgreSQL || d == Dialect::Informix || d == Dialect::Cassandra || d == Dialect::MonetDb ||
       d == Dialect::CnosDb || isLakehouseSql(d) || isDataFusionSql(d) || d == Dialect::IoTDbTable);
  p.supportsCommaJoinLateral =
      (d == Dialect::PostgreSQL || d == Dialect::Trino || d == Dialect::GoogleSql ||
       d == Dialect::SparkSql || d == Dialect::CouchbaseSql || d == Dialect::Snowflake);
}

} // namespace

Dialect referenceEngineDialect(CoreReferenceEngine engine) noexcept {
  switch (engine) {
  case CoreReferenceEngine::Postgres: return Dialect::PostgreSQL;
  case CoreReferenceEngine::MySql: return Dialect::MySQL;
  case CoreReferenceEngine::MariaDb: return Dialect::MariaDB;
  case CoreReferenceEngine::Oracle: return Dialect::Oracle;
  case CoreReferenceEngine::SqlServer: return Dialect::SQLServer;
  case CoreReferenceEngine::H2: return Dialect::H2;
  case CoreReferenceEngine::SparkSql: return Dialect::SparkSql;
  case CoreReferenceEngine::Snowflake: return Dialect::Snowflake;
  case CoreReferenceEngine::Trino: return Dialect::Trino;
  }
  return Dialect::PostgreSQL;
}

DialectProfile referenceEngineProfile(CoreReferenceEngine engine,
                                      SqlExtension ext) noexcept {
  return DialectProfile{referenceEngineDialect(engine), ext};
}

bool isExactReferenceEngine(DialectProfile profile, CoreReferenceEngine engine) noexcept {
  return profile == DialectProfile{referenceEngineDialect(engine), SqlExtension::None};
}

namespace detail {

DialectTypeTraits computeTypeTraitsFromSpec(const DialectSpec &spec) noexcept {
  DialectTypeTraits traits;
  applyTypeFamilyDefaults(traits, spec);
  applyTypeOverrides(traits, spec);
  return traits;
}

DialectConversionTraits computeConversionTraitsFromSpec(const DialectSpec &spec) noexcept {
  DialectConversionTraits traits;
  applyConversionFamilyDefaults(traits, spec);
  applyConversionOverrides(traits, spec);
  return traits;
}

DialectParserTraits computeParserTraitsFromSpec(const DialectSpec &spec) noexcept {
  DialectParserTraits traits;
  applyParserFamilyDefaults(traits, spec);
  applyParserOverrides(traits, spec);
  return traits;
}

} // namespace detail

DialectTypeTraits dialectTypeTraits(DialectProfile profile) noexcept {
  return builtinDialectManifest(profile).capabilities.type;
}

DialectTypeTraits dialectTypeTraits(Dialect dialect) noexcept {
  return dialectTypeTraits(DialectProfile{dialect, SqlExtension::None});
}

DialectConversionTraits dialectConversionTraits(DialectProfile profile) noexcept {
  return builtinDialectManifest(profile).capabilities.conversion;
}

DialectConversionTraits dialectConversionTraits(Dialect dialect) noexcept {
  return dialectConversionTraits(DialectProfile{dialect, SqlExtension::None});
}

DialectParserTraits dialectParserTraits(DialectProfile profile) noexcept {
  return builtinDialectManifest(profile).capabilities.parser;
}

DialectParserTraits dialectParserTraits(Dialect dialect) noexcept {
  return dialectParserTraits(DialectProfile{dialect, SqlExtension::None});
}

} // namespace quesail::sql::compiler
