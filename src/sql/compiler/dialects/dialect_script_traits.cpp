// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dialect_manifest_builders.hpp"
#include "quesail/sql/compiler/dialect_builtin_manifest.hpp"
#include "quesail/sql/compiler/dialect_script_traits.hpp"

namespace quesail::sql::compiler {

Dialect scriptReferenceDialect(ScriptRefEngine engine) noexcept {
  switch (engine) {
  case ScriptRefEngine::Db2: return Dialect::Db2;
  case ScriptRefEngine::Informix: return Dialect::Informix;
  case ScriptRefEngine::SqlAnywhere: return Dialect::SqlAnywhere;
  case ScriptRefEngine::Pinot: return Dialect::Pinot;
  }
  return Dialect::PostgreSQL;
}

DialectProfile scriptReferenceProfile(ScriptRefEngine engine,
                                      SqlExtension ext) noexcept {
  return DialectProfile{scriptReferenceDialect(engine), ext};
}

namespace detail {

DialectTransactionTraits computeTransactionTraits(DialectProfile profile) noexcept {
  const Dialect d = profile.dialect;
  DialectTransactionTraits t;
  t.usesSimplifiedBeginCommitRollback = d == Dialect::Snowflake;
  t.usesSqlServerTransactions = d == Dialect::SQLServer;
  t.usesPostgresTransactions = d == Dialect::PostgreSQL;
  t.usesSqliteTransactions = d == Dialect::SQLite;
  t.supportsTiDbSetTransactionProbe = d == Dialect::TiDB;
  t.supportsOracleSetTransaction = d == Dialect::Oracle;
  t.supportsInformixBegin = d == Dialect::Informix;
  t.supportsMonetDbTransactions = d == Dialect::MonetDb;
  t.supportsNetezzaBegin = d == Dialect::Netezza;
  t.supportsH2Transactions = d == Dialect::H2;
  t.tracksTransactionScriptState = d == Dialect::PostgreSQL || d == Dialect::SQLite ||
      d == Dialect::Netezza || d == Dialect::H2 || d == Dialect::Snowflake ||
      d == Dialect::Informix || d == Dialect::MonetDb;
  t.clearsDeclarationsOnMySqlRollback = d == Dialect::MySQL;
  t.rejectsNestedBegin = d == Dialect::Informix || d == Dialect::MonetDb;
  t.preservesStateOnUnmatchedRollback = d == Dialect::H2 || d == Dialect::Snowflake ||
      d == Dialect::Informix || d == Dialect::MonetDb;
  t.keepsH2StateOnMissingSavepoint = d == Dialect::H2;
  t.foldsSavepointNames = d == Dialect::SQLite;
  t.beginsImplicitlyOnSavepoint = d == Dialect::SQLite;
  return t;
}

DialectTemporalTraits computeTemporalTraitsFromSpec(const DialectSpec &spec) noexcept {
  const Dialect d = spec.profile.dialect;
  DialectTemporalTraits t;
  t.isPostgres = d == Dialect::PostgreSQL;
  t.isOracle = d == Dialect::Oracle;
  t.isH2 = d == Dialect::H2;
  t.isTrino = d == Dialect::Trino;
  t.isHsqlDb = d == Dialect::HsqlDb;
  t.isFlink = d == Dialect::Flink;
  t.isVertica = d == Dialect::Vertica;
  t.isNetezza = d == Dialect::Netezza;
  t.isMonetDb = d == Dialect::MonetDb;
  t.isFirebird = d == Dialect::Firebird;
  const bool mysqlFamily = spec.family == DialectFamily::MySql;
  t.supportsStandardIntervalSpec = mysqlFamily || t.isPostgres || t.isOracle || t.isH2 ||
      t.isTrino || t.isFlink || t.isHsqlDb || t.isVertica || t.isNetezza;
  t.requiresIntervalLeadingField = t.isOracle || t.isH2 || t.isTrino || t.isHsqlDb || t.isFlink;
  t.allowsQuotedExtractField = t.isPostgres || t.isH2;
  return t;
}

DialectScriptTraits computeScriptTraitsFromSpec(const DialectSpec &spec) noexcept {
  const DialectProfile profile = spec.profile;
  const Dialect d = profile.dialect;
  DialectScriptTraits t;
  t.isPostgres = d == Dialect::PostgreSQL;
  t.isMySql = d == Dialect::MySQL;
  t.isMariaDb = d == Dialect::MariaDB;
  t.isTiDb = d == Dialect::TiDB;
  t.isOracle = d == Dialect::Oracle;
  t.isSqlServer = d == Dialect::SQLServer;
  t.isSqlite = d == Dialect::SQLite;
  t.isSqlAnywhere = d == Dialect::SqlAnywhere;
  t.isCassandra = d == Dialect::Cassandra;
  t.isDrill = d == Dialect::Drill;
  t.isDb2 = d == Dialect::Db2;
  t.isInformix = d == Dialect::Informix;
  t.isDerby = d == Dialect::Derby;
  t.isPinot = d == Dialect::Pinot;
  t.isTrino = d == Dialect::Trino;
  t.isFirebird = d == Dialect::Firebird;
  t.isIoTDbTree = d == Dialect::IoTDbTree;
  t.isH2 = d == Dialect::H2;
  t.isHsqlDb = d == Dialect::HsqlDb;
  t.isCubrid = d == Dialect::Cubrid;
  t.isCouchbaseSql = d == Dialect::CouchbaseSql;
  t.isDruid = d == Dialect::Druid;
  t.isKsqlDb = d == Dialect::KsqlDb;
  t.isNetezza = d == Dialect::Netezza;
  t.isSnowflake = d == Dialect::Snowflake;
  t.isYdb = d == Dialect::Ydb;
  t.isCnosDb = d == Dialect::CnosDb;
  t.isMonetDb = d == Dialect::MonetDb;
  t.isVertica = d == Dialect::Vertica;
  t.isTdengine = d == Dialect::Tdengine;
  t.isQuestDb = d == Dialect::QuestDb;
  t.isTeradata = d == Dialect::Teradata;
  t.isGoogleSql = d == Dialect::GoogleSql;
  t.isFireboltFamily = quesail::sql::compiler::isFireboltFamily(profile.extension);
  t.isTimesTenFamily = quesail::sql::compiler::isTimesTenFamily(profile.extension);

  t.forcesCaseSensitiveIdentifiers = t.isCouchbaseSql || t.isCassandra || t.isDruid ||
      t.isPinot || t.isKsqlDb || t.isNetezza;
  t.tracksOverlayNamespaceSelection = t.isCassandra;
  t.usesBaseCatalogWhenRelationsEmpty = t.isCouchbaseSql || t.isH2;
  t.tracksExplicitTransactionState = t.isPostgres || t.isSqlite || t.isNetezza ||
      t.isH2 || t.isSnowflake || t.isInformix || t.isMonetDb;
  t.preservesStateOnUnmatchedRollback = t.isH2 || t.isSnowflake || t.isInformix || t.isMonetDb;
  t.usesMySqlRollbackDeclarationClear = t.isMySql;
  t.foldsSavepointNames = t.isSqlite;
  t.keepsH2StateOnMissingSavepoint = t.isH2;
  const DialectFamily fam = spec.family;
  t.usesGoBatchSeparator = (fam == DialectFamily::SqlServer);
  t.usesOracleSlashSeparator = (fam == DialectFamily::Oracle);
  t.usesFirebirdSetTerm = (fam == DialectFamily::Firebird);
  t.usesClientLineEnd =
      (fam == DialectFamily::SqlServer || fam == DialectFamily::Oracle ||
       fam == DialectFamily::MySql);
  t.supportsPostgresPackageScript = (fam == DialectFamily::Postgres);
  t.supportsOracleTriggerScript = (fam == DialectFamily::Oracle);
  t.recordsOracleReturningModifiers =
      (fam == DialectFamily::Oracle && profile.extension == SqlExtension::None);
  return t;
}

} // namespace detail

DialectTransactionTraits dialectTransactionTraits(DialectProfile profile) noexcept {
  return builtinDialectManifest(profile).capabilities.transaction;
}

DialectTransactionTraits dialectTransactionTraits(Dialect dialect) noexcept {
  return dialectTransactionTraits(DialectProfile{dialect, SqlExtension::None});
}

DialectTemporalTraits dialectTemporalTraits(DialectProfile profile) noexcept {
  return builtinDialectManifest(profile).capabilities.temporal;
}

DialectTemporalTraits dialectTemporalTraits(Dialect dialect) noexcept {
  return dialectTemporalTraits(DialectProfile{dialect, SqlExtension::None});
}

DialectScriptTraits dialectScriptTraits(DialectProfile profile) noexcept {
  return builtinDialectManifest(profile).script;
}

DialectScriptTraits dialectScriptTraits(Dialect dialect) noexcept {
  return dialectScriptTraits(DialectProfile{dialect, SqlExtension::None});
}

} // namespace quesail::sql::compiler
