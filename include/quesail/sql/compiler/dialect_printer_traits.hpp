// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include <cstdint>

namespace quesail::sql::compiler {

/**
 * Orthogonal printer and CST-formatter capability traits derived from
 * DialectSpec / Dialect. Keeps printer*.cpp and cst_formatter_layout.cpp
 * free of direct Dialect:: comparisons.
 *
 * Belongs to quesail_sql_syntax (zero Qt, C++17, no quesail_sql_sema dependency).
 */
struct DialectPrinterTraits {
  // Core reference-engine identity flags (exact Dialect enum match, ignoring extension)
  bool isPostgresEngine = false;
  bool isMySqlEngine = false;
  bool isMariaDbEngine = false;
  bool isOracleEngine = false;
  bool isSqlServerEngine = false;
  bool isH2Engine = false;
  bool isSparkSqlEngine = false;
  bool isTrinoEngine = false;
  bool isExactPostgresProfile = false;
  bool isExactMySqlProfile = false;
  bool isExactMariaDbProfile = false;
  bool isExactOracleProfile = false;
  bool isExactSqlServerProfile = false;
  bool isMySqlOrMariaDbEngine = false;
  bool isMySqlFamilyEngine = false;

  // Non-core engine printer/formatter identity flags (exact Dialect enum match)
  bool isSqliteEngine = false;
  bool isDb2Engine = false;
  bool isFirebirdEngine = false;
  bool isTiDbEngine = false;
  bool isOceanBaseEngine = false;
  bool isCnosDbEngine = false;
  bool isCubridEngine = false;
  bool isDerbyEngine = false;
  bool isExasolEngine = false;
  bool isHsqlDbEngine = false;
  bool isInformixEngine = false;
  bool isMonetDbEngine = false;
  bool isQuestDbEngine = false;
  bool isTeradataEngine = false;

  // Statement, query & clause printing capabilities
  bool supportsWindowExcludeClause = false;          // PostgreSQL, SQLite
  bool supportsNativeNamedWindows = false;           // PostgreSQL
  bool supportsLockingReadTarget = false;            // MySQL family, PG, Oracle, H2
  bool supportsMySqlPartitionSelection = false;      // MySQL, TiDB, Oracle
  bool supportsNativeTopPercent = false;             // Oracle
  bool supportsRecursiveCteSearchCycle = false;      // PostgreSQL
  bool supportsCteMaterializedTarget = false;        // PostgreSQL, SQLite
  bool supportsUseSchemaCommand = false;             // MonetDb (SET SCHEMA)
  bool supportsUseDatabaseCommand = false;           // MySQL, SQLServer (USE)
  bool supportsMySqlOrMariaDb = false;               // MySQL, MariaDB
  bool supportsMySqlOrTiDb = false;                  // MySQL, TiDB
  bool supportsMySqlDiagnosticOptions = false;       // MySQL, MariaDB
  bool supportsIdentityOverrideSyntax = false;       // PG, Firebird, HsqlDb
  bool supportsNativeMinusSetOp = false;             // Oracle (non-Dameng), OceanBase
  bool supportsNativeRowValueConstructor = false;    // MySQL
  bool supportsValuesQueryTarget = false;            // MySQL, PG, SQLite, H2, Db2, Trino, Derby
  bool supportsTableValuesTarget = false;            // MySQL, PG, H2, Trino
  bool supportsBeginTransactionWord = false;         // SQLServer, MonetDb
  bool supportsNativeSnapshotIsolation = false;      // MonetDb
  bool supportsDerivedTableAliasRequired = true;     // generic default
  bool supportsNativeUnnestTypeSyntax = false;       // Trino
  bool supportsNativeFirebirdProcedure = false;      // Firebird
  bool supportsNativeExasolSkyline = false;          // Exasol
  bool supportsNativeDerbyTrigger = false;           // Derby
  bool supportsNativeHsqlDbPeriod = false;           // HsqlDb

  // DDL, type & index printing capabilities
  bool supportsFirebirdArrayBounds = false;          // Firebird
  bool supportsH2ArrayCardinalities = false;         // H2
  bool supportsSignedNumericModifier = false;        // MariaDB
  bool supportsPersistentGeneratedColumn = false;    // MariaDB
  bool supportsOceanBaseIndexScope = false;          // OceanBase
  bool supportsOceanBaseTableOptions = false;        // OceanBase
  bool supportsTiDbAutoRandom = false;               // TiDB
  bool supportsTiDbTtlOptions = false;               // TiDB
  bool supportsTiDbIndexAdvisor = false;             // TiDB
  bool supportsTiDbRecovery = false;                 // TiDB
  bool supportsTiDbAdminShowDdl = false;             // TiDB
  bool supportsCubridDdlSyntax = false;              // Cubrid
  bool supportsMySqlDdlPartition = false;            // MySQL

  // Expression, literal & operator printing capabilities
  bool supportsIntervalTarget = false;               // MySQL family, Oracle, H2, Trino, PG, HsqlDb
  bool supportsTypedCastSyntax = true;               // false on SQLServer, SQLite
  bool supportsMySqlHexByteLiteral = false;          // MySQL, MariaDB
  bool supportsNativeRowTupleExpr = false;           // H2, MariaDB, Trino
  bool supportsNativeArrayLiteral = false;           // PG, H2, Trino
  bool supportsFirebirdHexOrError = false;           // Firebird
  bool supportsHsqlDbTemporalUnary = false;          // HsqlDb
  bool supportsNativeIntervalType = false;           // PG, HsqlDb, etc.

  // CST formatter layout & contextual keyword capabilities
  bool formatsExasolPreferenceClause = false;        // Exasol
  bool formatsTeradataSampleClause = false;          // Teradata
  bool formatsQuestDbJoinKeywords = false;           // QuestDb
  bool formatsInformixSessionSyntax = false;         // Informix
  bool formatsMonetDbKeywords = false;               // MonetDb
  bool formatsCnosDbKeywords = false;                // CnosDb
  bool formatsHierarchyKeywords = false;             // Oracle, Exasol
  bool formatsFirebirdRoutineSyntax = false;         // Firebird
  bool formatsOracleRoutineSyntax = false;           // Oracle
  bool formatsSqlServerBatchGo = false;              // SQLServer
  bool formatsOracleSlashTerminator = false;         // Oracle
  bool formatsPostgresRoutineBodies = false;         // PostgreSQL
  bool formatsPostgresColonSyntax = false;           // PostgreSQL
  bool formatsSparkColonParam = false;               // SparkSql
  bool formatsReplaceStatement = false;              // MySQL family, SQLite
  bool formatsSqlServerApplyJoin = false;            // SQLServer, Oracle
  bool formatsSqlServerOutputClause = false;         // SQLServer
  bool formatsH2MergeReturning = false;              // H2
  bool formatsDb2MergeElseIgnore = false;            // Db2
  bool formatsTrinoPrepareHeader = false;            // Trino
};

DialectPrinterTraits dialectPrinterTraits(Dialect dialect) noexcept;
DialectPrinterTraits dialectPrinterTraits(DialectProfile profile) noexcept;

} // namespace quesail::sql::compiler
