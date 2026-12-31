// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dialect_manifest_builders.hpp"
#include "quesail/sql/compiler/dialect_builtin_manifest.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"

namespace quesail::sql::compiler {

Dialect derbySemanticDialect() noexcept {
  return Dialect::Derby;
}

namespace detail {

DialectSemanticTraits computeSemanticTraitsFromSpec(const DialectSpec &spec) noexcept {
  const DialectProfile profile = spec.profile;
  const Dialect d = profile.dialect;
  const SqlExtension ext = profile.extension;

  DialectSemanticTraits t;
  t.isPostgres = (d == Dialect::PostgreSQL);
  t.isMySql = (d == Dialect::MySQL);
  t.isMariaDb = (d == Dialect::MariaDB);
  t.isTiDb = (d == Dialect::TiDB);
  t.isOceanBase = (d == Dialect::OceanBase);
  t.isOracle = (d == Dialect::Oracle);
  t.isSqlServer = (d == Dialect::SQLServer);
  t.isSqlite = (d == Dialect::SQLite);
  t.isDb2 = (d == Dialect::Db2);
  t.isDerby = (d == Dialect::Derby);
  t.isH2 = (d == Dialect::H2);
  t.isHsqlDb = (d == Dialect::HsqlDb);
  t.isFirebird = (d == Dialect::Firebird);
  t.isTrino = (d == Dialect::Trino);
  t.isSnowflake = (d == Dialect::Snowflake);
  t.isGoogleSql = (d == Dialect::GoogleSql);
  t.isSparkSql = (d == Dialect::SparkSql);
  t.isFlink = (d == Dialect::Flink);
  t.isCassandra = (d == Dialect::Cassandra);
  t.isCouchbaseSql = (d == Dialect::CouchbaseSql);
  t.isCubrid = (d == Dialect::Cubrid);
  t.isSqlAnywhere = (d == Dialect::SqlAnywhere);
  t.isKsqlDb = (d == Dialect::KsqlDb);
  t.isNetezza = (d == Dialect::Netezza);
  t.isVoltDb = (d == Dialect::VoltDb);
  t.isPinot = (d == Dialect::Pinot);
  t.isIoTDbTree = (d == Dialect::IoTDbTree);
  t.isIoTDbTable = (d == Dialect::IoTDbTable);
  t.isTdengine = (d == Dialect::Tdengine);
  t.isInfluxDb3 = (d == Dialect::InfluxDb3);
  t.isQuestDb = (d == Dialect::QuestDb);
  t.isTeradata = (d == Dialect::Teradata);
  t.isExasol = (d == Dialect::Exasol);
  t.isMonetDb = (d == Dialect::MonetDb);
  t.isInformix = (d == Dialect::Informix);
  t.isDruid = (d == Dialect::Druid);
  t.isDrill = (d == Dialect::Drill);
  t.isDremio = (d == Dialect::Dremio);
  t.isDatabend = (d == Dialect::Databend);
  t.isImpala = (d == Dialect::Impala);
  t.isPhoenix = (d == Dialect::Phoenix);
  t.isVertica = (d == Dialect::Vertica);
  t.isYdb = (d == Dialect::Ydb);
  t.isSapHana = (d == Dialect::SapHana);
  t.isCnosDb = (d == Dialect::CnosDb);
  t.isIgnite2 = (d == Dialect::Ignite2);
  t.isAccess = (d == Dialect::Access);

  t.isNativePostgres = (t.isPostgres && ext == SqlExtension::None);
  t.isNativeMySql = (t.isMySql && ext == SqlExtension::None);
  t.isNativeOracle = (t.isOracle && ext == SqlExtension::None);
  t.isNativeSqlServer = (t.isSqlServer && ext == SqlExtension::None);
  t.isNativeDb2 = (t.isDb2 && ext == SqlExtension::None);
  t.isNativeTrino = (t.isTrino && ext == SqlExtension::None);
  t.isMySqlOrMariaDb = (t.isMySql || t.isMariaDb);
  t.isMySqlFamily = isMySqlDialect(d);
  t.isPostgresFamily = spec.isFamily(DialectFamily::Postgres);
  t.isSqlServerFamily = spec.isFamily(DialectFamily::SqlServer);
  t.isGreenplumExt = isGreenplumFamily(ext);
  t.isFireboltExt = isFireboltFamily(ext);
  t.isTimesTenExt = isTimesTenFamily(ext);
  t.isNativeMariaDb = (t.isMariaDb && ext == SqlExtension::None);
  t.isPostgresOrDb2 = (t.isPostgres || t.isDb2);
  t.isTiDbOrOceanBase = (t.isTiDb || t.isOceanBase);
  t.isSqlServerOrOracle = (t.isSqlServer || t.isOracle);
  t.isOracleOrPostgres = (t.isOracle || t.isPostgres);
  t.isDrillOrDruid = (t.isDrill || t.isDruid);

  t.validatesWarehouseQualify =
      isWarehouseSql(d) || t.isSnowflake || t.isDremio || t.isTeradata;
  t.validatesHierarchy =
      t.isOracle || t.isExasol || ext == SqlExtension::EdbAdvancedServer ||
      ext == SqlExtension::OpenGauss;
  t.validatesViewColumnNames =
      t.isSqlServer || t.isMySql || t.isMariaDb || t.isOceanBase;
  t.usesScriptContextNames =
      t.isOracle || t.isTiDb || t.isDb2 || t.isTrino || t.isPostgres ||
      t.isFirebird || t.isDrill || t.isCassandra || t.isPinot ||
      t.isSqlAnywhere || t.isH2 || t.isInformix || t.isMonetDb ||
      ext == SqlExtension::Vitess;
  t.supportsNamedArguments =
      t.isPostgres || t.isOracle || t.isSqlServer || t.isSnowflake || isWarehouseSql(d);
  t.usesStrictDmlAssignments = t.isPostgres || t.isOracle || t.isSqlServer;
  t.usesCaseSensitiveCtasKeys =
      isLakehouseSql(d) || t.isExasol || t.isNetezza ||
      isGreenplumFamily(ext) || isFireboltFamily(ext) || t.isMonetDb;
  t.bindsQualifyInputFirst =
      t.isH2 || isWarehouseSql(d) || isLakehouseSql(d) || t.isSnowflake ||
      t.isTeradata || t.isPinot || t.isExasol ||
      ext == SqlExtension::DuckDb || ext == SqlExtension::Redshift ||
      ext == SqlExtension::FabricWarehouse;
  t.allowsExpressionAliases =
      isMySqlDialect(d) || t.isSqlite || isWarehouseSql(d) ||
      isLakehouseSql(d) || t.isSnowflake || isDataFusionSql(d) || t.isVertica;
  t.usesDeclaredColumnMetadata =
      isLakehouseSql(d) || isMppSql(d) || t.isInformix || t.isSapHana ||
      t.isPhoenix || t.isQuestDb || t.isCnosDb || t.isIoTDbTable ||
      t.isTdengine || ext == SqlExtension::RisingWave ||
      ext == SqlExtension::GBase8a || ext == SqlExtension::GBase8c ||
      isIgniteSql(d) || t.isAccess || isInterSystemsSql(d) ||
      isEmbeddedJavaSql(d) || t.isFlink ||
      ext == SqlExtension::SpannerPostgres ||
      isDorisGrammar(ext);
  t.usesActiveProfileForDeclaredColumn =
      t.isH2 || ext == SqlExtension::SpannerPostgres ||
      isDorisGrammar(ext);
  t.usesPostgresOrderAliasRules = t.isPostgres;
  t.supportsOpenGaussOracleCompat = (ext == SqlExtension::OpenGauss);
  t.supportsOracleCompatDual = (ext == SqlExtension::EdbAdvancedServer || ext == SqlExtension::OpenGauss);
  t.supportsOracleCompatCollections = (t.isNativeOracle || ext == SqlExtension::Dameng || ext == SqlExtension::OpenGauss);
  t.supportsEdbOrOpenGaussHierarchy = (ext == SqlExtension::EdbAdvancedServer || ext == SqlExtension::OpenGauss);
  return t;
}

} // namespace detail

DialectSemanticTraits dialectSemanticTraits(DialectProfile profile) noexcept {
  return builtinDialectManifest(profile).semantic;
}

DialectSemanticTraits dialectSemanticTraits(Dialect dialect) noexcept {
  return dialectSemanticTraits(DialectProfile{dialect, SqlExtension::None});
}

} // namespace quesail::sql::compiler
