#include "quesail/sql/compiler/dialect_spec.hpp"

namespace quesail::sql::compiler {
namespace {

bool isTimeSeriesDialect(Dialect dialect) noexcept {
  return dialect == Dialect::QuestDb || dialect == Dialect::InfluxDb3 ||
         dialect == Dialect::CnosDb || dialect == Dialect::Tdengine ||
         dialect == Dialect::IoTDbTable || dialect == Dialect::IoTDbTree;
}

DialectFamily classifyFamily(Dialect dialect) noexcept {
  if (dialect == Dialect::PostgreSQL) return DialectFamily::Postgres;
  if (isMySqlDialect(dialect)) return DialectFamily::MySql;
  if (dialect == Dialect::Oracle) return DialectFamily::Oracle;
  if (dialect == Dialect::SQLServer) return DialectFamily::SqlServer;
  if (dialect == Dialect::SQLite) return DialectFamily::Sqlite;
  if (dialect == Dialect::Db2) return DialectFamily::Db2;
  if (dialect == Dialect::Firebird) return DialectFamily::Firebird;
  if (isWarehouseSql(dialect)) return DialectFamily::Warehouse;
  if (isLakehouseSql(dialect)) return DialectFamily::Lakehouse;
  if (isMppSql(dialect)) return DialectFamily::Mpp;
  if (isTimeSeriesDialect(dialect)) return DialectFamily::TimeSeries;
  if (isEmbeddedJavaSql(dialect)) return DialectFamily::EmbeddedJava;
  if (isInterSystemsSql(dialect)) return DialectFamily::InterSystems;
  return DialectFamily::Other;
}

void applyFamilyDefaults(DialectSpec &s) {
  const Dialect d = s.profile.dialect;
  const SqlExtension ext = s.profile.extension;

  s.canonicalName = dialectProfileName(s.profile);
  s.family = classifyFamily(d);
  s.caseInsensitiveIdentifiers = caseInsensitiveIdentifiers(d);
  s.usesCoreSqlGrammar = usesCoreSqlGrammar(ext);
  s.analysisOnly = analysisOnlyProfile(s.profile);
  s.supportsQualify = supportsQualify(d, ext);

  switch (s.family) {
  case DialectFamily::Postgres:
    s.engineFamily = "postgresql";
    s.quoteStyle = IdentifierQuoteStyle::DoubleQuote;
    s.defaultSchema = "public";
    s.pagination = PlanPaginationStyle::LimitOffset;
    s.supportsNullsOrdering = true;
    s.supportsCteMaterializedHint = true;
    s.supportsRecursiveKeyword = true;
    s.supportsAsOnDerivedTable = true;
    s.supportsBooleanLiterals = true;
    s.supportsNativeValues = true;
    s.supportsReturning = true;
    s.supportsOnConflict = true;
    s.supportsIlike = true;
    s.supportsSimilarTo = usesCoreSqlGrammar(ext);
    s.supportsSqlJsonValueQuery = usesCoreSqlGrammar(ext);
    s.supportsFullOuterJoin = true;
    s.supportsLateral = true;
    s.supportsDistinctOn = true;
    s.nullsSortHighByDefault = true;
    s.collapsesArrayDimensionsToOne = true;
    s.supportsUntypedStringLiteral = true;
    s.supportsSequenceObject = true;
    s.sequenceNoCacheSpelling = "CACHE 1";
    s.supportsCreateSequenceIfNotExists = true;
    s.supportsDeleteUsing = true;
    s.supportsParallelScan = true;
    break;
  case DialectFamily::MySql:
    s.engineFamily = "mysql";
    s.quoteStyle = IdentifierQuoteStyle::Backtick;
    s.defaultSchema = "";
    s.pagination = PlanPaginationStyle::LimitMaxOffset;
    s.supportsNullsOrdering = false;
    s.supportsRecursiveKeyword = true;
    s.supportsAsOnDerivedTable = true;
    s.supportsBooleanLiterals = true;
    s.supportsNativeValues = false;
    s.concatUsesFunction = true;
    s.distinctFromSupported = true;
    s.distinctFromOperator = "<=>";
    s.supportsOnDuplicateKey = true;
    s.supportsRegexp = true;
    s.supportsRlike = true;
    s.supportsSqlJsonValueQuery = true;
    s.supportsFullOuterJoin = false;
    s.supportsLateral = (d == Dialect::MySQL || d == Dialect::OceanBase);
    s.nullsSortHighByDefault = false;
    s.supportsMergeJoin = false;
    break;
  case DialectFamily::Oracle:
    s.engineFamily = "oracle";
    s.quoteStyle = IdentifierQuoteStyle::DoubleQuote;
    s.defaultSchema = "";
    s.pagination = PlanPaginationStyle::OffsetFetch;
    s.supportsNullsOrdering = true;
    s.supportsRecursiveKeyword = false;
    s.supportsAsOnDerivedTable = false;
    s.requiresDualForTablelessSelect = true;
    s.supportsBooleanLiterals = false;
    s.supportsNativeValues = false;
    s.emptyStringIsNull = true;
    s.supportsNullableEmptyString = true;
    s.exceptKeyword = "MINUS";
    s.distinctFromSupported = false;
    s.supportsReturning = true;
    s.supportsHierarchyClauses = true;
    s.supportsSqlJsonValueQuery = true;
    s.supportsFullOuterJoin = true;
    s.supportsLateral = true;
    s.nullsSortHighByDefault = true;
    s.supportsSequenceObject = true;
    s.sequenceNoCacheSpelling = "NOCACHE";
    s.supportsCreateSequenceIfNotExists = false;
    s.supportsDeleteMultiFrom = true;
    s.supportsOracleIntegerNumberMapping = true;
    s.supportsParallelScan = true;
    break;
  case DialectFamily::SqlServer:
    s.engineFamily = "sqlserver";
    s.quoteStyle = IdentifierQuoteStyle::Bracket;
    s.defaultSchema = "dbo";
    s.pagination = PlanPaginationStyle::TopOrOffsetFetch;
    s.supportsNullsOrdering = false;
    s.supportsRecursiveKeyword = false;
    s.supportsAsOnDerivedTable = true;
    s.supportsBooleanLiterals = false;
    s.supportsNativeValues = true;
    s.concatUsesFunction = true;
    s.distinctFromSupported = false;
    s.supportsSqlJsonValueQuery = true;
    s.supportsFullOuterJoin = true;
    s.supportsLateral = false;
    s.nullsSortHighByDefault = false;
    s.maxCaseNestingDepth = 10;
    s.supportsSqlServerIdentityPseudoCols = true;
    s.supportsSysQualifiedTypes = true;
    s.supportsSqlServerXmlType = true;
    s.supportsSequenceObject = true;
    s.sequenceNoCacheSpelling = "NO CACHE";
    s.supportsCreateSequenceIfNotExists = false;
    s.supportsParallelScan = true;
    break;
  case DialectFamily::Sqlite:
    s.engineFamily = "sqlite";
    s.quoteStyle = IdentifierQuoteStyle::DoubleQuote;
    s.defaultSchema = "main";
    s.pagination = PlanPaginationStyle::LimitNegOneOffset;
    s.supportsNullsOrdering = true;
    s.supportsRecursiveKeyword = true;
    s.supportsAsOnDerivedTable = true;
    s.supportsBooleanLiterals = true;
    s.supportsNativeValues = true;
    s.supportsReturning = true;
    s.supportsOnConflict = true;
    s.supportsRegexp = true;
    s.supportsFullOuterJoin = true;
    s.supportsLateral = false;
    s.nullsSortHighByDefault = false;
    s.supportsGroupingSets = false;
    s.supportsSqliteLooseKeywords = true;
    s.supportsHashJoin = false;
    s.supportsMergeJoin = false;
    s.supportsPartitionPruning = false;
    break;
  case DialectFamily::Db2:
    s.engineFamily = "db2";
    s.quoteStyle = IdentifierQuoteStyle::DoubleQuote;
    s.pagination = PlanPaginationStyle::OffsetFetch;
    s.supportsSqlJsonValueQuery = true;
    s.supportsSequenceObject = true;
    s.sequenceNoCacheSpelling = "NO CACHE";
    break;
  case DialectFamily::Firebird:
    s.engineFamily = "firebird";
    s.quoteStyle = IdentifierQuoteStyle::DoubleQuote;
    s.pagination = PlanPaginationStyle::OffsetFetch;
    s.supportsReturning = true;
    s.supportsSimilarTo = true;
    s.supportsSequenceObject = true;
    s.sequenceNoCacheSpelling = "NO CACHE";
    break;
  case DialectFamily::Warehouse:
    s.engineFamily = "warehouse";
    s.quoteStyle = IdentifierQuoteStyle::Backtick;
    s.storageLayout = StorageLayout::Columnar;
    s.supportsComplexCollectionTypes = true;
    s.supportsParallelScan = true;
    s.supportsBitmapOrIndexScan = false;
    s.scanIoMultiplier = 0.25;
    break;
  case DialectFamily::Lakehouse:
    s.engineFamily = "lakehouse";
    s.quoteStyle = IdentifierQuoteStyle::DoubleQuote;
    s.storageLayout = StorageLayout::Columnar;
    s.supportsParallelScan = true;
    s.supportsBitmapOrIndexScan = false;
    s.scanIoMultiplier = 0.25;
    break;
  case DialectFamily::Mpp:
    s.engineFamily = "mpp";
    s.quoteStyle = IdentifierQuoteStyle::DoubleQuote;
    s.storageLayout = StorageLayout::Columnar;
    s.supportsParallelScan = true;
    s.scanIoMultiplier = 0.4;
    break;
  case DialectFamily::TimeSeries:
    s.engineFamily = "timeseries";
    s.quoteStyle = IdentifierQuoteStyle::DoubleQuote;
    s.storageLayout = StorageLayout::Columnar;
    s.supportsParallelScan = true;
    s.scanIoMultiplier = 0.3;
    break;
  case DialectFamily::EmbeddedJava:
    s.engineFamily = "embedded-java";
    s.quoteStyle = IdentifierQuoteStyle::DoubleQuote;
    break;
  case DialectFamily::InterSystems:
    s.engineFamily = "intersystems";
    s.quoteStyle = IdentifierQuoteStyle::DoubleQuote;
    break;
  case DialectFamily::Other:
    s.engineFamily = "generic";
    s.quoteStyle = IdentifierQuoteStyle::DoubleQuote;
    break;
  }
}

void applyPerDialectOverrides(DialectSpec &s) {
  switch (s.profile.dialect) {
  case Dialect::MySQL:
    s.engineFamily = "mysql";
    break;
  case Dialect::MariaDB:
    s.engineFamily = "mariadb";
    s.supportsReturning = true;
    s.supportsLateral = false;
    s.truthTestPrecedence = 3;
    s.supportsSequenceObject = true;
    break;
  case Dialect::OceanBase:
    s.engineFamily = "oceanbase-mysql";
    s.storageLayout = StorageLayout::HybridHtap;
    s.supportsParallelScan = true;
    s.scanIoMultiplier = 0.9;
    break;
  case Dialect::TiDB:
    s.engineFamily = "tidb";
    s.supportsLateral = false;
    s.storageLayout = StorageLayout::HybridHtap;
    s.supportsParallelScan = true;
    s.scanIoMultiplier = 0.85;
    break;
  case Dialect::H2:
    s.engineFamily = "h2";
    s.defaultSchema = "PUBLIC";
    break;
  case Dialect::Trino:
    s.engineFamily = "trino";
    s.supportsIlike = true;
    s.supportsRegexp = true;
    s.supportsComplexCollectionTypes = true;
    s.storageLayout = StorageLayout::Columnar;
    s.supportsParallelScan = true;
    s.supportsBitmapOrIndexScan = false;
    s.scanIoMultiplier = 0.25;
    break;
  case Dialect::SparkSql:
    s.engineFamily = "spark";
    s.supportsIlike = true;
    s.supportsRegexp = true;
    s.supportsRlike = true;
    break;
  case Dialect::GoogleSql:
    s.engineFamily = "googlesql";
    break;
  case Dialect::Snowflake:
    s.engineFamily = "snowflake";
    s.defaultSchema = "PUBLIC";
    s.supportsIlike = true;
    s.supportsRegexp = true;
    s.supportsRlike = true;
    s.storageLayout = StorageLayout::Columnar;
    s.supportsParallelScan = true;
    s.scanIoMultiplier = 0.25;
    break;
  case Dialect::Impala:
    s.engineFamily = "impala";
    s.supportsComplexCollectionTypes = true;
    s.supportsRegexp = true;
    s.supportsRlike = true;
    break;
  case Dialect::Dremio:
    s.engineFamily = "dremio";
    break;
  case Dialect::Databend:
    s.engineFamily = "databend";
    s.supportsIlike = true;
    break;
  case Dialect::Kylin:
    s.engineFamily = "kylin";
    break;
  case Dialect::SapHana:
    s.engineFamily = "saphana";
    break;
  case Dialect::Phoenix:
    s.engineFamily = "phoenix";
    break;
  case Dialect::Informix:
    s.engineFamily = "informix";
    break;
  case Dialect::Vertica:
    s.engineFamily = "vertica";
    s.supportsIlike = true;
    break;
  case Dialect::Teradata:
    s.engineFamily = "teradata";
    break;
  case Dialect::Exasol:
    s.engineFamily = "exasol";
    s.supportsHierarchyClauses = true;
    break;
  case Dialect::Netezza:
    s.engineFamily = "netezza";
    s.supportsIlike = true;
    break;
  case Dialect::QuestDb:
    s.engineFamily = "questdb";
    break;
  case Dialect::InfluxDb3:
    s.engineFamily = "influxdb3";
    break;
  case Dialect::CnosDb:
    s.engineFamily = "cnosdb";
    break;
  case Dialect::Tdengine:
    s.engineFamily = "tdengine";
    break;
  case Dialect::IoTDbTable:
    s.engineFamily = "iotdb-table";
    break;
  case Dialect::IoTDbTree:
    s.engineFamily = "iotdb-tree";
    break;
  case Dialect::Ignite2:
    s.engineFamily = "ignite2";
    break;
  case Dialect::Ignite3:
    s.engineFamily = "ignite3";
    break;
  case Dialect::Access:
    s.engineFamily = "access";
    s.quoteStyle = IdentifierQuoteStyle::Bracket;
    s.preferredStringLiteralQuote = '"';
    break;
  case Dialect::Iris:
    s.engineFamily = "iris";
    break;
  case Dialect::Cache:
    s.engineFamily = "cache";
    break;
  case Dialect::HsqlDb:
    s.engineFamily = "hsqldb";
    s.supportsSimilarTo = true;
    break;
  case Dialect::Derby:
    s.engineFamily = "derby";
    break;
  case Dialect::Flink:
    s.engineFamily = "flink";
    break;
  case Dialect::Cassandra:
    s.engineFamily = "cassandra";
    s.preservesOpaqueTypeModifiers = true;
    s.supportsComplexCollectionTypes = true;
    break;
  case Dialect::MonetDb:
    s.engineFamily = "monetdb";
    break;
  case Dialect::Ydb:
    s.engineFamily = "ydb";
    break;
  case Dialect::Drill:
    s.engineFamily = "drill";
    s.defaultSchema = "dfs";
    break;
  case Dialect::Druid:
    s.engineFamily = "druid";
    break;
  case Dialect::Pinot:
    s.engineFamily = "pinot";
    break;
  case Dialect::Cubrid:
    s.engineFamily = "cubrid";
    break;
  case Dialect::SqlAnywhere:
    s.engineFamily = "sqlanywhere";
    s.quoteStyle = IdentifierQuoteStyle::Bracket;
    break;
  case Dialect::KsqlDb:
    s.engineFamily = "ksqldb";
    s.supportsComplexCollectionTypes = true;
    break;
  case Dialect::VoltDb:
    s.engineFamily = "voltdb";
    break;
  case Dialect::CouchbaseSql:
    s.engineFamily = "couchbase";
    s.preferredStringLiteralQuote = '"';
    s.allowsEmptyIdentifierName = true;
    break;
  case Dialect::PostgreSQL:
  case Dialect::Oracle:
  case Dialect::SQLite:
  case Dialect::SQLServer:
  case Dialect::Db2:
  case Dialect::Firebird:
  case Dialect::Count:
    break;
  }
}

void applyExtensionOverrides(DialectSpec &s) {
  const Dialect d = s.profile.dialect;
  const SqlExtension ext = s.profile.extension;

  // Plan-SQL opt-in baseline matches the verified emitter matrix.
  s.supportsPlanSql = false;

  if (d == Dialect::PostgreSQL) {
    const bool isPgCompat =
        ext == SqlExtension::None || ext == SqlExtension::HighGo ||
        ext == SqlExtension::Vastbase || ext == SqlExtension::PolarDbPostgres ||
        ext == SqlExtension::IvorySql;
    if (isPgCompat || ext == SqlExtension::OpenGauss) {
      s.supportsPlanSql = true;
      s.engineFamily = (ext == SqlExtension::OpenGauss) ? "opengauss" : "postgresql";
    } else if (ext == SqlExtension::DuckDb) {
      // Keep supportsPlanSql = false so DuckDB does not route to the PG SQL emitter unexpectedly.
      s.supportsPlanSql = false;
      s.engineFamily = "duckdb";
      s.storageLayout = StorageLayout::Columnar;
      s.supportsBitmapOrIndexScan = false;
      s.scanIoMultiplier = 0.25;
      s.hashJoinMultiplier = 0.7;
      s.supportsQualify = true;
    } else if (ext == SqlExtension::CockroachDb) {
      s.engineFamily = "cockroachdb";
    } else if (ext == SqlExtension::YugabyteDb) {
      s.engineFamily = "yugabytedb";
    } else if (ext == SqlExtension::EdbAdvancedServer) {
      s.engineFamily = "edb";
      s.supportsHierarchyClauses = true;
    }
    return;
  }

  if ((d == Dialect::MySQL || d == Dialect::MariaDB ||
       d == Dialect::OceanBase || d == Dialect::TiDB) &&
      ext == SqlExtension::None) {
    s.supportsPlanSql = true;
    return;
  }

  if (d == Dialect::MySQL && ext == SqlExtension::ClickHouse) {
    s.supportsPlanSql = true;
    s.engineFamily = "clickhouse";
    s.pagination = PlanPaginationStyle::LimitOffset;
    s.supportsNullsOrdering = true;
    s.supportsRecursiveKeyword = false;
    s.distinctFromSupported = false;
    s.distinctFromOperator = "";
    s.supportsIlike = true;
    s.supportsPrewhere = true;
    s.supportsFullOuterJoin = true;
    s.supportsLateral = false;
    s.supportsQualify = true;
    s.nullsSortHighByDefault = true;
    s.storageLayout = StorageLayout::Columnar;
    s.supportsMergeJoin = false;
    s.supportsParallelScan = true;
    s.supportsBitmapOrIndexScan = false;
    s.scanIoMultiplier = 0.2;
    s.hashJoinMultiplier = 0.75;
    return;
  }

  if (d == Dialect::MySQL && isOlapExtension(ext)) {
    s.supportsComplexCollectionTypes = true;
    s.storageLayout = StorageLayout::Columnar;
    s.supportsParallelScan = true;
    s.scanIoMultiplier = 0.3;
    s.engineFamily = (ext == SqlExtension::StarRocks) ? "starrocks" : "doris";
    return;
  }

  if (d == Dialect::SQLite && ext == SqlExtension::None) {
    s.supportsPlanSql = true;
    return;
  }

  if (d == Dialect::Oracle &&
      (ext == SqlExtension::None || ext == SqlExtension::Dameng ||
       ext == SqlExtension::OceanBaseOracle)) {
    s.supportsPlanSql = true;
    if (ext == SqlExtension::Dameng) {
      s.engineFamily = "dameng";
    } else if (ext == SqlExtension::OceanBaseOracle) {
      s.engineFamily = "oceanbase-oracle";
      s.storageLayout = StorageLayout::HybridHtap;
      s.scanIoMultiplier = 0.9;
    } else {
      s.engineFamily = "oracle";
    }
    return;
  }

  if (d == Dialect::SQLServer && ext == SqlExtension::None) {
    s.supportsPlanSql = true;
    return;
  }

  if (ext == SqlExtension::EdbAdvancedServer) {
    s.supportsHierarchyClauses = true;
  }
}

} // namespace

DialectSpec buildBuiltinDialectSpec(DialectProfile profile) {
  DialectSpec s;
  s.profile = profile;
  applyFamilyDefaults(s);
  applyPerDialectOverrides(s);
  applyExtensionOverrides(s);

  const Dialect d = profile.dialect;
  const SqlExtension ext = profile.extension;

  // Identifier case folding for quick-fix quoting.
  switch (d) {
  case Dialect::Oracle:
  case Dialect::Db2:
  case Dialect::Firebird:
  case Dialect::Snowflake:
  case Dialect::H2:
  case Dialect::Exasol:
  case Dialect::SapHana:
  case Dialect::Derby:
  case Dialect::HsqlDb:
    s.identifierCaseFolding = IdentifierCaseFolding::Upper;
    break;
  case Dialect::PostgreSQL:
    s.identifierCaseFolding = IdentifierCaseFolding::Lower;
    break;
  default:
    s.identifierCaseFolding = IdentifierCaseFolding::Preserve;
    break;
  }

  // Exact quote styles for quick-fix and schema migration generators.
  if (d == Dialect::MySQL || d == Dialect::MariaDB || d == Dialect::TiDB ||
      d == Dialect::SparkSql || d == Dialect::GoogleSql) {
    s.quickFixQuoteStyle = IdentifierQuoteStyle::Backtick;
  } else if (d == Dialect::SQLServer || d == Dialect::Access) {
    s.quickFixQuoteStyle = IdentifierQuoteStyle::Bracket;
  } else {
    s.quickFixQuoteStyle = IdentifierQuoteStyle::DoubleQuote;
  }

  if (isMySqlDialect(d) || d == Dialect::SparkSql ||
      d == Dialect::GoogleSql || d == Dialect::Flink || d == Dialect::Impala) {
    s.migrationQuoteStyle = IdentifierQuoteStyle::Backtick;
  } else if (d == Dialect::SQLServer || d == Dialect::Access || d == Dialect::SqlAnywhere) {
    s.migrationQuoteStyle = IdentifierQuoteStyle::Bracket;
  } else {
    s.migrationQuoteStyle = IdentifierQuoteStyle::DoubleQuote;
  }

  s.supportsCreateOrAlterView = (d == Dialect::SQLServer);
  s.supportsCreateOrReplaceView = (d != Dialect::SQLite && d != Dialect::SQLServer);
  s.supportsTransactionalDdl =
      (d == Dialect::PostgreSQL || d == Dialect::SQLite ||
       ext == SqlExtension::DuckDb || d == Dialect::SQLServer);
  s.usesTransactionKeywordInBeginCommit = (d == Dialect::SQLServer);
  s.supportsExecutableFkCascade = (d != Dialect::SQLite);
  s.usesMySqlForeignKeyDropSyntax = (d == Dialect::MySQL || d == Dialect::MariaDB);
  s.usesMySqlRenameTableSyntax = (d == Dialect::MySQL || d == Dialect::MariaDB);
  s.usesSpRenameForRename = (d == Dialect::SQLServer);

  // Doris conversion target classification.
  if (ext == SqlExtension::StarRocks) s.dorisTargetKind = DorisTargetKind::StarRocks;
  else if (ext == SqlExtension::ClickHouse) s.dorisTargetKind = DorisTargetKind::ClickHouse;
  else if (d == Dialect::PostgreSQL) s.dorisTargetKind = DorisTargetKind::Postgres;
  else if (d == Dialect::MySQL || d == Dialect::MariaDB || d == Dialect::TiDB)
    s.dorisTargetKind = DorisTargetKind::MySqlFamily;
  else if (d == Dialect::SQLServer) s.dorisTargetKind = DorisTargetKind::SqlServer;
  else if (d == Dialect::GoogleSql || ext == SqlExtension::BigQuery)
    s.dorisTargetKind = DorisTargetKind::BigQuery;
  else if (ext == SqlExtension::DuckDb) s.dorisTargetKind = DorisTargetKind::DuckDb;
  else s.dorisTargetKind = DorisTargetKind::Other;

  if (ext == SqlExtension::StarRocks || d == Dialect::MySQL || d == Dialect::MariaDB ||
      d == Dialect::TiDB || ext == SqlExtension::ClickHouse ||
      d == Dialect::GoogleSql || ext == SqlExtension::BigQuery) {
    s.dorisQuoteStyle = IdentifierQuoteStyle::Backtick;
  } else if (d == Dialect::SQLServer) {
    s.dorisQuoteStyle = IdentifierQuoteStyle::Bracket;
  } else {
    s.dorisQuoteStyle = IdentifierQuoteStyle::DoubleQuote;
  }
  s.dorisSupportsNativeTryCast =
      (d == Dialect::SQLServer || d == Dialect::Snowflake || ext == SqlExtension::DuckDb ||
       d == Dialect::Trino || d == Dialect::SparkSql || ext == SqlExtension::DatabricksSql);
  s.emitsStandardPrimaryKeyForDoris =
      (d == Dialect::PostgreSQL || d == Dialect::MySQL || d == Dialect::MariaDB ||
       d == Dialect::TiDB || d == Dialect::SQLServer);

  return s;
}

} // namespace quesail::sql::compiler
