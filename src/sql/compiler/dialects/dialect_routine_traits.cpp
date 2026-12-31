// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dialect_manifest_builders.hpp"
#include "quesail/sql/compiler/dialect_builtin_manifest.hpp"
#include "quesail/sql/compiler/dialect_routine_traits.hpp"

namespace quesail::sql::compiler {

Dialect firebirdRoutineDialect() noexcept {
  return Dialect::Firebird;
}

namespace detail {

DialectRoutineTraits computeRoutineTraitsFromSpec(const DialectSpec &spec) noexcept {
  const Dialect d = spec.profile.dialect;
  const SqlExtension ext = spec.profile.extension;

  DialectRoutineTraits t;
  t.isOracleEngine = (d == Dialect::Oracle);
  t.isPostgresEngine = (d == Dialect::PostgreSQL);
  t.isSqlServerEngine = (d == Dialect::SQLServer);
  t.isMySqlEngine = (d == Dialect::MySQL);
  t.isMySqlFamilyEngine = isMySqlDialect(d);
  t.isMariaDbEngine = (d == Dialect::MariaDB);
  t.isFirebirdEngine = (d == Dialect::Firebird);
  t.isTiDbEngine = (d == Dialect::TiDB);
  t.isSqliteEngine = (d == Dialect::SQLite);

  t.isMySqlEventDialect = t.isMySqlEngine || t.isMariaDbEngine;
  t.allowsMySqlRoutineScope =
      isMySqlDialect(d) && !t.isTiDbEngine && ext != SqlExtension::HighGoMySql;
  t.usesSecurityDefinerDefault = t.isMySqlEventDialect || t.isOracleEngine;
  t.rejectsStoredRoutines = t.isTiDbEngine;
  t.supportsOracleCompatPackage =
      t.isOracleEngine ||
      ext == SqlExtension::EdbAdvancedServer ||
      ext == SqlExtension::HighGo ||
      ext == SqlExtension::OpenGauss ||
      ext == SqlExtension::MariaDbOracle;
  t.supportsPostgresAnonymousBlock =
      t.isPostgresEngine &&
      (ext == SqlExtension::EdbAdvancedServer || ext == SqlExtension::OpenGauss);
  t.supportsOracleExistenceGuard =
      t.isOracleEngine && ext != SqlExtension::Dameng;
  t.supportsCreateIfNotExists = t.isMySqlEventDialect || t.isOracleEngine;
  t.supportsStackedDiagnostics = !t.isMariaDbEngine;
  t.supportsMySqlReplicaKeyword = t.isMySqlEngine;
  t.supportsMySqlDefaultInSet = t.isMariaDbEngine;
  t.supportsFirebirdExecuteBlock = t.isFirebirdEngine;
  t.supportsPostgresBareReturn = t.isPostgresEngine;
  t.supportsPostgresExternalRoutine = t.isPostgresEngine;
  t.supportsPostgresCorpusAttributes = t.isPostgresEngine;
  t.usesDialectDdlFunctions = (d == Dialect::Cassandra);
  const bool noExt = (ext == SqlExtension::None);
  t.isExactMySqlProfile = t.isMySqlEngine && noExt;
  t.isExactPostgresProfile = t.isPostgresEngine && noExt;
  t.isExactOracleProfile = t.isOracleEngine && noExt;
  t.supportsOpenGaussPlSqlCompat = (ext == SqlExtension::OpenGauss);
  t.supportsOracleCompatCollections = (ext == SqlExtension::None || ext == SqlExtension::Dameng || ext == SqlExtension::OpenGauss);
  t.supportsOracleCompatCollectionIntIndex = (ext == SqlExtension::Dameng || ext == SqlExtension::OpenGauss);
  t.supportsOracleCompatForall = (t.isOracleEngine || ext == SqlExtension::OpenGauss);
  t.supportsOracleCompatBulkForallProfile = (ext == SqlExtension::None || ext == SqlExtension::OpenGauss);
  t.supportsOracleCompatBulkSelect = ((t.isOracleEngine && (ext == SqlExtension::None || ext == SqlExtension::Dameng)) || ext == SqlExtension::OpenGauss);
  t.supportsPostgresSingularReturn = (ext == SqlExtension::EdbAdvancedServer || ext == SqlExtension::HighGo || ext == SqlExtension::OpenGauss);
  t.supportsOpenGaussRoutineAttributes = (ext == SqlExtension::OpenGauss);

  return t;
}

} // namespace detail

DialectRoutineTraits dialectRoutineTraits(DialectProfile profile) noexcept {
  return builtinDialectManifest(profile).capabilities.routine;
}

DialectRoutineTraits dialectRoutineTraits(Dialect dialect) noexcept {
  return dialectRoutineTraits(DialectProfile{dialect, SqlExtension::None});
}

} // namespace quesail::sql::compiler
