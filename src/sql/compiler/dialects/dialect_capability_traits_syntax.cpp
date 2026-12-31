// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dialect_manifest_builders.hpp"
#include "quesail/sql/compiler/dialect_builtin_manifest.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"

namespace quesail::sql::compiler {

namespace detail {

DialectLexerTraits computeLexerTraits(DialectProfile profile) noexcept {
  const Dialect d = profile.dialect;
  const SqlExtension ext = profile.extension;
  DialectLexerTraits t;

  t.isPostgres = d == Dialect::PostgreSQL;
  t.isMySql = isMySqlDialect(d);
  t.isExactMySql = d == Dialect::MySQL;
  t.isNativeMySql = isExactReferenceEngine(profile, CoreReferenceEngine::MySql);
  t.isTiDb = d == Dialect::TiDB;
  t.isOracle = d == Dialect::Oracle;
  t.isSqlServer = d == Dialect::SQLServer;
  t.isSqlite = d == Dialect::SQLite;
  t.isGoogleSql = d == Dialect::GoogleSql;
  t.isSparkSql = d == Dialect::SparkSql;
  t.isFlink = d == Dialect::Flink;
  t.isCassandra = d == Dialect::Cassandra;
  t.isMonetDb = d == Dialect::MonetDb;
  t.isH2 = d == Dialect::H2;
  t.isYdb = d == Dialect::Ydb;
  t.isDrill = d == Dialect::Drill;
  t.isPinot = d == Dialect::Pinot;
  t.isCubrid = d == Dialect::Cubrid;
  t.isSqlAnywhere = d == Dialect::SqlAnywhere;
  t.isKsqlDb = d == Dialect::KsqlDb;
  t.isNetezza = d == Dialect::Netezza;
  t.isVoltDb = d == Dialect::VoltDb;
  t.isCouchbase = d == Dialect::CouchbaseSql;
  t.isSnowflake = d == Dialect::Snowflake;
  t.isImpala = d == Dialect::Impala;
  t.isDatabend = d == Dialect::Databend;
  t.isFirebird = d == Dialect::Firebird;
  t.isAccess = d == Dialect::Access;
  t.isIoTDbTree = d == Dialect::IoTDbTree;
  t.isTrino = d == Dialect::Trino;
  t.isDb2 = d == Dialect::Db2;
  t.isInformix = d == Dialect::Informix;
  t.isQuestDb = d == Dialect::QuestDb;
  t.isTdengine = d == Dialect::Tdengine;
  t.isInfluxDb3 = d == Dialect::InfluxDb3;
  t.isTeradata = d == Dialect::Teradata;
  t.isExasol = d == Dialect::Exasol;
  t.isSapHana = d == Dialect::SapHana;
  t.isHsqlDb = d == Dialect::HsqlDb;
  t.isVertica = d == Dialect::Vertica;
  t.isFireboltFamily = isFireboltFamily(ext);

  t.supportsDollarDigitParam = t.isInfluxDb3 || t.isQuestDb || t.isSnowflake;
  t.supportsDollarIdentParam = t.isInfluxDb3 || t.isSnowflake;
  t.supportsQuestionParam =
      t.isMySql || t.isSqlite || t.isFirebird || t.isTrino || t.isDb2 ||
      ext == SqlExtension::Dameng || t.isGoogleSql || t.isSnowflake ||
      d == Dialect::Dremio || d == Dialect::Kylin || d == Dialect::SapHana ||
      d == Dialect::Phoenix || t.isInformix || isMppSql(d) || t.isTdengine ||
      isIgniteSql(d) || isInterSystemsSql(d) || t.isAccess ||
      isEmbeddedJavaSql(d) || t.isCassandra || t.isMonetDb || t.isFlink ||
      ext == SqlExtension::CrateDb || t.isDrill || d == Dialect::Druid ||
      t.isPinot || t.isCubrid || t.isSqlAnywhere || t.isVoltDb ||
      isTimesTenFamily(ext) || t.isSparkSql || (t.isSqlServer && ext == SqlExtension::None);
  t.supportsHexBlobXQuote = t.isSqlite || t.isH2 || t.isTrino || d == Dialect::Snowflake;
  t.supportsNumericDurationSuffix =
      t.isQuestDb || t.isTdengine || ext == SqlExtension::KwDb;
  t.supportsArrowJsonOp = t.isExactMySql || t.isTiDb || t.isKsqlDb || t.isSparkSql || t.isSqlite || t.isTrino || t.isSnowflake;
  t.supportsDoubleArrowJsonOp = t.isExactMySql || t.isTiDb || t.isSparkSql || t.isSqlite;
  t.supportsBacktickIdentifier =
      t.isMySql || t.isSqlite || t.isFlink || t.isYdb || t.isCubrid ||
      (t.isSqlAnywhere && ext != SqlExtension::SapIq) || t.isKsqlDb ||
      t.isIoTDbTree;
  t.supportsBracketIdentifier =
      t.isSqlServer || t.isSqlite || t.isCubrid || t.isSqlAnywhere || t.isAccess;
  t.supportsDoubleQuoteIdentByDefault = !t.isAccess && !t.isIoTDbTree;
  t.supportsColonParameter =
      t.isOracle || t.isSqlite || t.isSqlAnywhere || t.isDb2;
  t.supportsAlternativeQuote = t.isOracle || t.isFirebird;
  t.supportsAtSymbolToken = t.isOracle || t.isInformix || t.isSnowflake || t.isH2;
  t.supportsBracketOperatorTokens =
      t.isPostgres || t.isGoogleSql || t.isSparkSql || t.isSnowflake ||
      isDataFusionSql(d) || t.isH2 || t.isTrino || t.isFlink || t.isFirebird ||
      d == Dialect::Ignite3 || t.isDrill || t.isKsqlDb || t.isImpala ||
      ext == SqlExtension::ClickHouse || isOlapExtension(ext);
  t.supportsEscapeFormFeedAndUnicode = t.isPostgres || t.isSnowflake;
  return t;
}

DialectParserSyntaxTraits computeSyntaxTraits(DialectProfile profile) noexcept {
  const Dialect d = profile.dialect;
  const SqlExtension ext = profile.extension;
  DialectParserSyntaxTraits t;

  t.isPostgres = d == Dialect::PostgreSQL;
  t.isMySql = isMySqlDialect(d);
  t.isExactMySql = d == Dialect::MySQL;
  t.isMariaDb = d == Dialect::MariaDB;
  t.isTiDb = d == Dialect::TiDB;
  t.isOceanBase = d == Dialect::OceanBase;
  t.isOracle = d == Dialect::Oracle;
  t.isSqlServer = d == Dialect::SQLServer;
  t.isSqlite = d == Dialect::SQLite;
  t.isH2 = d == Dialect::H2;
  t.isHsqlDb = d == Dialect::HsqlDb;
  t.isDb2 = d == Dialect::Db2;
  t.isDerby = d == Dialect::Derby;
  t.isFirebird = d == Dialect::Firebird;
  t.isTrino = d == Dialect::Trino;
  t.isGoogleSql = d == Dialect::GoogleSql;
  t.isFlink = d == Dialect::Flink;
  t.isCassandra = d == Dialect::Cassandra;
  t.isCubrid = d == Dialect::Cubrid;
  t.isImpala = d == Dialect::Impala;
  t.isDatabend = d == Dialect::Databend;
  t.isAccess = d == Dialect::Access;
  t.isSapHana = d == Dialect::SapHana;
  t.isTdengine = d == Dialect::Tdengine;
  t.isCnosDb = d == Dialect::CnosDb;
  t.isIoTDbTable = d == Dialect::IoTDbTable;
  t.isNetezza = d == Dialect::Netezza;

  t.isNativePostgres = isExactReferenceEngine(profile, CoreReferenceEngine::Postgres);
  t.isCorePostgres = t.isPostgres && usesCoreSqlGrammar(ext);
  t.isNativeMySql = isExactReferenceEngine(profile, CoreReferenceEngine::MySql);
  t.isNativeOracle = isExactReferenceEngine(profile, CoreReferenceEngine::Oracle);
  t.isNativeSqlServer = isExactReferenceEngine(profile, CoreReferenceEngine::SqlServer);
  t.isMySqlOrMariaDb = t.isExactMySql || t.isMariaDb;
  t.isCoreMySqlOrMariaDb = t.isMySqlOrMariaDb && ext == SqlExtension::None;
  t.isOracleNonDameng = t.isOracle && ext != SqlExtension::Dameng;
  t.supportsWithRecursive =
      t.isPostgres || t.isSqlite || t.isExactMySql || t.isMariaDb || t.isTiDb || t.isTrino || d == Dialect::Snowflake || ext == SqlExtension::BigQuery || d == Dialect::Teradata;
  t.supportsCteMaterialized = t.isPostgres || t.isSqlite || ext == SqlExtension::ClickHouse;
  t.supportsPositionedCurrentOf =
      t.isOracle || t.isSqlServer || t.isFirebird || t.isDerby || t.isCorePostgres;
  t.supportsNamedWindows =
      t.isPostgres || t.isH2 || t.isSqlite || t.isFirebird ||
      d == Dialect::Kylin || d == Dialect::SparkSql || t.isFlink || ext == SqlExtension::BigQuery ||
      (t.isTrino && ext != SqlExtension::PrestoSql);
  t.supportsWindowExclude = t.isPostgres || t.isSqlite || t.isH2;
  t.supportsWindowFilter = t.isPostgres || t.isH2 || t.isSqlite || t.isTrino;
  t.supportsTableQuery = t.isPostgres || t.isExactMySql || t.isTiDb || t.isH2 || t.isTrino;
  t.supportsValuesQuery =
      t.isPostgres || t.isSqlite || t.isExactMySql || t.isTiDb || t.isH2 || t.isDb2 ||
      t.isDerby || t.isTrino || d == Dialect::Snowflake || d == Dialect::Kylin || d == Dialect::Drill ||
      d == Dialect::Druid || d == Dialect::SparkSql || t.isMariaDb || t.isCubrid || t.isFlink || d == Dialect::Impala;
  t.supportsInsertConflictTargets = t.isPostgres || t.isFirebird || t.isHsqlDb;
  t.supportsPostgresDropDatabase =
      t.isPostgres && (usesCoreSqlGrammar(ext) || ext == SqlExtension::OpenGauss || ext == SqlExtension::YugabyteDb);
  t.supportsTimeZoneTypeModifier = t.isTrino || t.isFirebird || t.isHsqlDb || t.isFlink || d == Dialect::Snowflake || ext == SqlExtension::Hive;
  t.allowsMinusOperator =
      t.isOracle || t.isH2 || t.isOceanBase || ext == SqlExtension::EdbAdvancedServer ||
      ext == SqlExtension::OpenGauss || (d == Dialect::SparkSql && ext == SqlExtension::None) || d == Dialect::Teradata;
  t.supportsSetOperandParens = !t.isSqlite;
  t.supportsOpenGaussLargeSequence =
      ext == SqlExtension::OpenGauss || ext == SqlExtension::Vastbase || ext == SqlExtension::GBase8c;
  t.supportsIncrementalMaterializedView = (ext == SqlExtension::OpenGauss);
  t.supportsOpenGaussIndexPartitionScope = (ext == SqlExtension::OpenGauss);
  t.supportsOracleStyleMergeConditions = (ext == SqlExtension::OpenGauss);
  t.supportsOrderSiblingsBy = (t.isOracle || ext == SqlExtension::EdbAdvancedServer || ext == SqlExtension::OpenGauss);
  t.supportsOracleBulkSelect = (t.isNativeOracle || ext == SqlExtension::Dameng || ext == SqlExtension::OpenGauss);
  return t;
}

} // namespace detail

DialectLexerTraits lexerDialectTraits(DialectProfile profile) noexcept {
  return builtinDialectManifest(profile).capabilities.lexer;
}

DialectLexerTraits lexerDialectTraits(Dialect dialect) noexcept {
  return lexerDialectTraits(DialectProfile{dialect, SqlExtension::None});
}

DialectParserSyntaxTraits syntaxDialectTraits(DialectProfile profile) noexcept {
  return builtinDialectManifest(profile).capabilities.syntax;
}

DialectParserSyntaxTraits syntaxDialectTraits(Dialect dialect) noexcept {
  return syntaxDialectTraits(DialectProfile{dialect, SqlExtension::None});
}

} // namespace quesail::sql::compiler
