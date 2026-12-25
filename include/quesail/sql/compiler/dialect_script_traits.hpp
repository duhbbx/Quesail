// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "dialect_capability_traits.hpp"

namespace quesail::sql::compiler {

/**
 * Additional reference dialects needed by script/catalog overlay logic beyond
 * CoreReferenceEngine. Keeps direct Dialect:: literals centralized in
 * quesail_sql_syntax.
 */
enum class ScriptRefEngine {
  Db2,
  Informix,
  SqlAnywhere,
  Pinot,
};

/**
 * Orthogonal transaction parsing and script-state tracking traits shared by
 * transaction.cpp and script_context_observe*.cpp.
 */
struct DialectTransactionTraits {
  bool usesSimplifiedBeginCommitRollback = false;
  bool usesSqlServerTransactions = false;
  bool usesPostgresTransactions = false;
  bool usesSqliteTransactions = false;
  bool supportsTiDbSetTransactionProbe = false;
  bool supportsOracleSetTransaction = false;
  bool supportsInformixBegin = false;
  bool supportsMonetDbTransactions = false;
  bool supportsNetezzaBegin = false;
  bool supportsH2Transactions = false;
  bool tracksTransactionScriptState = false;
  bool clearsDeclarationsOnMySqlRollback = false;
  bool rejectsNestedBegin = false;
  bool preservesStateOnUnmatchedRollback = false;
  bool keepsH2StateOnMissingSavepoint = false;
  bool foldsSavepointNames = false;
  bool beginsImplicitlyOnSavepoint = false;
};

/**
 * Orthogonal temporal/interval/EXTRACT traits shared by temporal.cpp.
 */
struct DialectTemporalTraits {
  bool isPostgres = false;
  bool isOracle = false;
  bool isH2 = false;
  bool isTrino = false;
  bool isHsqlDb = false;
  bool isFlink = false;
  bool isVertica = false;
  bool isNetezza = false;
  bool isMonetDb = false;
  bool isFirebird = false;
  bool supportsStandardIntervalSpec = false;
  bool requiresIntervalLeadingField = false;
  bool allowsQuotedExtractField = false;
};

/**
 * Orthogonal script-overlay and catalog-resolution traits shared by
 * script_context.cpp and script_context_observe*.cpp.
 */
struct DialectScriptTraits {
  // Exact engine identity traits used by dialect-specific catalog overlays
  bool isPostgres = false;
  bool isMySql = false;
  bool isMariaDb = false;
  bool isTiDb = false;
  bool isOracle = false;
  bool isSqlServer = false;
  bool isSqlite = false;
  bool isSqlAnywhere = false;
  bool isCassandra = false;
  bool isDrill = false;
  bool isDb2 = false;
  bool isInformix = false;
  bool isDerby = false;
  bool isPinot = false;
  bool isTrino = false;
  bool isFirebird = false;
  bool isIoTDbTree = false;
  bool isH2 = false;
  bool isHsqlDb = false;
  bool isCubrid = false;
  bool isCouchbaseSql = false;
  bool isDruid = false;
  bool isKsqlDb = false;
  bool isNetezza = false;
  bool isSnowflake = false;
  bool isYdb = false;
  bool isCnosDb = false;
  bool isMonetDb = false;
  bool isVertica = false;
  bool isTdengine = false;
  bool isQuestDb = false;
  bool isTeradata = false;
  bool isGoogleSql = false;
  bool isFireboltFamily = false;
  bool isTimesTenFamily = false;

  // Derived script-overlay policy traits
  bool forcesCaseSensitiveIdentifiers = false;
  bool tracksOverlayNamespaceSelection = false;
  bool usesBaseCatalogWhenRelationsEmpty = false;
  bool tracksExplicitTransactionState = false;
  bool preservesStateOnUnmatchedRollback = false;
  bool usesMySqlRollbackDeclarationClear = false;
  bool foldsSavepointNames = false;
  bool keepsH2StateOnMissingSavepoint = false;
  bool usesGoBatchSeparator = false;
  bool usesOracleSlashSeparator = false;
  bool usesFirebirdSetTerm = false;
  bool usesClientLineEnd = false;
  bool supportsPostgresPackageScript = false;
  bool supportsOracleTriggerScript = false;
  bool recordsOracleReturningModifiers = false;
};

Dialect scriptReferenceDialect(ScriptRefEngine engine) noexcept;
DialectProfile scriptReferenceProfile(ScriptRefEngine engine,
                                      SqlExtension ext = SqlExtension::None) noexcept;

DialectTransactionTraits dialectTransactionTraits(DialectProfile profile) noexcept;
DialectTransactionTraits dialectTransactionTraits(Dialect dialect) noexcept;

DialectTemporalTraits dialectTemporalTraits(DialectProfile profile) noexcept;
DialectTemporalTraits dialectTemporalTraits(Dialect dialect) noexcept;

DialectScriptTraits dialectScriptTraits(DialectProfile profile) noexcept;
DialectScriptTraits dialectScriptTraits(Dialect dialect) noexcept;

} // namespace quesail::sql::compiler
