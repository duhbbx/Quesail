// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"

namespace quesail::sql::compiler {

/**
 * Orthogonal semantic-analysis and model-lowering capability traits derived
 * from DialectProfile (dialect + extension). Keeps semantic*.cpp,
 * routine_semantic*.cpp, and model*.cpp free of direct Dialect enum comparisons.
 *
 * Belongs to quesail_sql_syntax (zero Qt, C++17, no quesail_sql_sema dependency).
 */
struct DialectSemanticTraits {
  // Exact Dialect enum identity flags (ignoring SqlExtension)
  bool isPostgres = false;
  bool isMySql = false;
  bool isMariaDb = false;
  bool isTiDb = false;
  bool isOceanBase = false;
  bool isOracle = false;
  bool isSqlServer = false;
  bool isSqlite = false;
  bool isDb2 = false;
  bool isDerby = false;
  bool isH2 = false;
  bool isHsqlDb = false;
  bool isFirebird = false;
  bool isTrino = false;
  bool isSnowflake = false;
  bool isGoogleSql = false;
  bool isSparkSql = false;
  bool isFlink = false;
  bool isCassandra = false;
  bool isCouchbaseSql = false;
  bool isCubrid = false;
  bool isSqlAnywhere = false;
  bool isKsqlDb = false;
  bool isNetezza = false;
  bool isVoltDb = false;
  bool isPinot = false;
  bool isIoTDbTree = false;
  bool isIoTDbTable = false;
  bool isTdengine = false;
  bool isInfluxDb3 = false;
  bool isQuestDb = false;
  bool isTeradata = false;
  bool isExasol = false;
  bool isMonetDb = false;
  bool isInformix = false;
  bool isDruid = false;
  bool isDrill = false;
  bool isDremio = false;
  bool isDatabend = false;
  bool isImpala = false;
  bool isPhoenix = false;
  bool isVertica = false;
  bool isYdb = false;
  bool isSapHana = false;
  bool isCnosDb = false;
  bool isIgnite2 = false;
  bool isAccess = false;

  // Derived profile-aware identity flags (dialect + extension)
  bool isNativePostgres = false;
  bool isNativeMySql = false;
  bool isNativeOracle = false;
  bool isNativeSqlServer = false;
  bool isNativeDb2 = false;
  bool isNativeTrino = false;
  bool isMySqlOrMariaDb = false;
  bool isMySqlFamily = false;
  bool isPostgresFamily = false;
  bool isSqlServerFamily = false;
  bool isGreenplumExt = false;
  bool isFireboltExt = false;
  bool isTimesTenExt = false;
  bool isNativeMariaDb = false;
  bool isPostgresOrDb2 = false;
  bool isTiDbOrOceanBase = false;
  bool isSqlServerOrOracle = false;
  bool isOracleOrPostgres = false;
  bool isDrillOrDruid = false;

  // Compound semantic & model-lowering capability flags
  bool validatesWarehouseQualify = false;
  bool validatesHierarchy = false;
  bool validatesViewColumnNames = false;
  bool usesScriptContextNames = false;
  bool supportsNamedArguments = false;
  bool usesStrictDmlAssignments = false;
  bool usesCaseSensitiveCtasKeys = false;
  bool bindsQualifyInputFirst = false;
  bool allowsExpressionAliases = false;
  bool usesDeclaredColumnMetadata = false;
  bool usesActiveProfileForDeclaredColumn = false;
  bool usesPostgresOrderAliasRules = false;
  bool supportsOpenGaussOracleCompat = false;
  bool supportsOracleCompatDual = false;
  bool supportsOracleCompatCollections = false;
  bool supportsEdbOrOpenGaussHierarchy = false;
};

/**
 * Reference dialect selector for semantic/model engines not included in
 * CoreReferenceEngine (Apache Derby).
 */
Dialect derbySemanticDialect() noexcept;

DialectSemanticTraits dialectSemanticTraits(DialectProfile profile) noexcept;
DialectSemanticTraits dialectSemanticTraits(Dialect dialect) noexcept;

} // namespace quesail::sql::compiler
