// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dialect_manifest_builders.hpp"
#include "quesail/sql/compiler/dialect_builtin_manifest.hpp"
#include "quesail/sql/compiler/dialect_printer_traits.hpp"

namespace quesail::sql::compiler {

namespace detail {

DialectPrinterTraits computePrinterTraits(DialectProfile profile) noexcept {
  const Dialect dialect = profile.dialect;
  DialectPrinterTraits t;

  switch (dialect) {
  case Dialect::PostgreSQL:
    t.isPostgresEngine = true;
    t.supportsWindowExcludeClause = true;
    t.supportsNativeNamedWindows = true;
    t.supportsLockingReadTarget = true;
    t.supportsRecursiveCteSearchCycle = true;
    t.supportsCteMaterializedTarget = true;
    t.supportsIdentityOverrideSyntax = true;
    t.supportsValuesQueryTarget = true;
    t.supportsTableValuesTarget = true;
    t.supportsIntervalTarget = true;
    t.supportsNativeArrayLiteral = true;
    t.supportsNativeIntervalType = true;
    t.formatsPostgresRoutineBodies = true;
    t.formatsPostgresColonSyntax = true;
    break;
  case Dialect::MySQL:
    t.isMySqlEngine = true;
    t.supportsLockingReadTarget = true;
    t.supportsMySqlPartitionSelection = true;
    t.supportsUseDatabaseCommand = true;
    t.supportsMySqlOrMariaDb = true;
    t.supportsMySqlOrTiDb = true;
    t.supportsMySqlDiagnosticOptions = true;
    t.supportsNativeRowValueConstructor = true;
    t.supportsValuesQueryTarget = true;
    t.supportsTableValuesTarget = true;
    t.supportsMySqlDdlPartition = true;
    t.supportsIntervalTarget = true;
    t.supportsMySqlHexByteLiteral = true;
    t.formatsReplaceStatement = true;
    break;
  case Dialect::MariaDB:
    t.isMariaDbEngine = true;
    t.supportsLockingReadTarget = true;
    t.supportsMySqlOrMariaDb = true;
    t.supportsMySqlDiagnosticOptions = true;
    t.supportsSignedNumericModifier = true;
    t.supportsPersistentGeneratedColumn = true;
    t.supportsIntervalTarget = true;
    t.supportsMySqlHexByteLiteral = true;
    t.supportsNativeRowTupleExpr = true;
    t.formatsReplaceStatement = true;
    break;
  case Dialect::OceanBase:
    t.isOceanBaseEngine = true;
    t.supportsLockingReadTarget = true;
    t.supportsNativeMinusSetOp = true;
    t.supportsOceanBaseIndexScope = true;
    t.supportsOceanBaseTableOptions = true;
    t.supportsIntervalTarget = true;
    t.formatsReplaceStatement = true;
    break;
  case Dialect::TiDB:
    t.isTiDbEngine = true;
    t.supportsLockingReadTarget = true;
    t.supportsMySqlPartitionSelection = true;
    t.supportsMySqlOrTiDb = true;
    t.supportsTiDbAutoRandom = true;
    t.supportsTiDbTtlOptions = true;
    t.supportsTiDbIndexAdvisor = true;
    t.supportsTiDbRecovery = true;
    t.supportsTiDbAdminShowDdl = true;
    t.supportsIntervalTarget = true;
    t.formatsReplaceStatement = true;
    break;
  case Dialect::Oracle:
    t.isOracleEngine = true;
    t.supportsLockingReadTarget = true;
    t.supportsMySqlPartitionSelection = true;
    t.supportsNativeTopPercent = true;
    t.supportsNativeMinusSetOp = true;
    t.supportsIntervalTarget = true;
    t.formatsHierarchyKeywords = true;
    t.formatsOracleRoutineSyntax = true;
    t.formatsOracleSlashTerminator = true;
    t.formatsSqlServerApplyJoin = true;
    break;
  case Dialect::SQLServer:
    t.isSqlServerEngine = true;
    t.supportsUseDatabaseCommand = true;
    t.supportsBeginTransactionWord = true;
    t.supportsTypedCastSyntax = false;
    t.formatsSqlServerBatchGo = true;
    t.formatsSqlServerApplyJoin = true;
    t.formatsSqlServerOutputClause = true;
    break;
  case Dialect::SQLite:
    t.isSqliteEngine = true;
    t.supportsWindowExcludeClause = true;
    t.supportsCteMaterializedTarget = true;
    t.supportsValuesQueryTarget = true;
    t.supportsTypedCastSyntax = false;
    t.formatsReplaceStatement = true;
    break;
  case Dialect::H2:
    t.isH2Engine = true;
    t.supportsLockingReadTarget = true;
    t.supportsValuesQueryTarget = true;
    t.supportsTableValuesTarget = true;
    t.supportsH2ArrayCardinalities = true;
    t.supportsIntervalTarget = true;
    t.supportsNativeRowTupleExpr = true;
    t.supportsNativeArrayLiteral = true;
    t.formatsH2MergeReturning = true;
    break;
  case Dialect::Db2:
    t.isDb2Engine = true;
    t.supportsValuesQueryTarget = true;
    t.formatsDb2MergeElseIgnore = true;
    break;
  case Dialect::Firebird:
    t.isFirebirdEngine = true;
    t.supportsIdentityOverrideSyntax = true;
    t.supportsNativeFirebirdProcedure = true;
    t.supportsFirebirdArrayBounds = true;
    t.supportsFirebirdHexOrError = true;
    t.formatsFirebirdRoutineSyntax = true;
    break;
  case Dialect::Trino:
    t.isTrinoEngine = true;
    t.supportsValuesQueryTarget = true;
    t.supportsTableValuesTarget = true;
    t.supportsNativeUnnestTypeSyntax = true;
    t.supportsIntervalTarget = true;
    t.supportsNativeRowTupleExpr = true;
    t.supportsNativeArrayLiteral = true;
    t.formatsTrinoPrepareHeader = true;
    break;
  case Dialect::SparkSql:
    t.isSparkSqlEngine = true;
    t.formatsSparkColonParam = true;
    break;
  case Dialect::CnosDb:
    t.isCnosDbEngine = true;
    t.formatsCnosDbKeywords = true;
    break;
  case Dialect::Cubrid:
    t.isCubridEngine = true;
    t.supportsCubridDdlSyntax = true;
    break;
  case Dialect::Derby:
    t.isDerbyEngine = true;
    t.supportsValuesQueryTarget = true;
    t.supportsNativeDerbyTrigger = true;
    break;
  case Dialect::Exasol:
    t.isExasolEngine = true;
    t.supportsNativeExasolSkyline = true;
    t.formatsExasolPreferenceClause = true;
    t.formatsHierarchyKeywords = true;
    break;
  case Dialect::HsqlDb:
    t.isHsqlDbEngine = true;
    t.supportsIdentityOverrideSyntax = true;
    t.supportsNativeHsqlDbPeriod = true;
    t.supportsIntervalTarget = true;
    t.supportsHsqlDbTemporalUnary = true;
    t.supportsNativeIntervalType = true;
    break;
  case Dialect::Informix:
    t.isInformixEngine = true;
    t.formatsInformixSessionSyntax = true;
    break;
  case Dialect::MonetDb:
    t.isMonetDbEngine = true;
    t.supportsUseSchemaCommand = true;
    t.supportsBeginTransactionWord = true;
    t.supportsNativeSnapshotIsolation = true;
    t.formatsMonetDbKeywords = true;
    break;
  case Dialect::QuestDb:
    t.isQuestDbEngine = true;
    t.formatsQuestDbJoinKeywords = true;
    break;
  case Dialect::Teradata:
    t.isTeradataEngine = true;
    t.formatsTeradataSampleClause = true;
    break;
  default:
    break;
  }

  const bool noExt = (profile.extension == SqlExtension::None);
  t.isExactPostgresProfile = t.isPostgresEngine && noExt;
  t.isExactMySqlProfile = t.isMySqlEngine && noExt;
  t.isExactMariaDbProfile = t.isMariaDbEngine && noExt;
  t.isExactOracleProfile = t.isOracleEngine && noExt;
  t.isExactSqlServerProfile = t.isSqlServerEngine && noExt;
  t.isMySqlOrMariaDbEngine = t.isMySqlEngine || t.isMariaDbEngine;
  t.isMySqlFamilyEngine = isMySqlDialect(dialect);
  if (profile.extension == SqlExtension::Dameng && t.isOracleEngine) {
    t.supportsNativeMinusSetOp = false;
  }
  return t;
}

} // namespace detail

DialectPrinterTraits dialectPrinterTraits(DialectProfile profile) noexcept {
  return builtinDialectManifest(profile).printer;
}

DialectPrinterTraits dialectPrinterTraits(Dialect dialect) noexcept {
  return dialectPrinterTraits(DialectProfile{dialect, SqlExtension::None});
}

} // namespace quesail::sql::compiler
