// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "dialect_capability_traits.hpp"
#include "dialect_spec.hpp"
#include <cstdint>

namespace quesail::sql::compiler {

/**
 * Orthogonal stored-routine, trigger, event, and procedural PL capability
 * traits shared by routine.cpp, routine_blocks*.cpp, and routine_printer.cpp.
 * Derived from DialectProfile (dialect + extension) so routine frontend and
 * emitter logic avoid scattering Dialect:: enum checks.
 */
struct DialectRoutineTraits {
  // Core routine engine categories (independent of SqlExtension)
  bool isOracleEngine = false;
  bool isPostgresEngine = false;
  bool isSqlServerEngine = false;
  bool isMySqlEngine = false;
  bool isMySqlFamilyEngine = false;
  bool isMariaDbEngine = false;
  bool isFirebirdEngine = false;
  bool isTiDbEngine = false;
  bool isSqliteEngine = false;

  // Derived routine, trigger, event, and PL capability predicates
  bool isMySqlEventDialect = false;              // MySQL || MariaDB
  bool allowsMySqlRoutineScope = false;          // MySQL family excluding TiDB and HighGoMySql
  bool usesSecurityDefinerDefault = false;       // MySQL || MariaDB || Oracle
  bool rejectsStoredRoutines = false;            // TiDB
  bool supportsOracleCompatPackage = false;      // Oracle || EDB/HighGo/OpenGauss/MariaDbOracle
  bool supportsPostgresAnonymousBlock = false;   // PostgreSQL with EdbAdvancedServer or OpenGauss
  bool supportsOracleExistenceGuard = false;     // Oracle && !Dameng
  bool supportsCreateIfNotExists = false;        // MySQL || MariaDB || Oracle
  bool supportsStackedDiagnostics = true;        // !MariaDB
  bool supportsMySqlReplicaKeyword = false;      // MySQL
  bool supportsMySqlDefaultInSet = false;        // MariaDB
  bool supportsFirebirdExecuteBlock = false;     // Firebird
  bool supportsPostgresBareReturn = false;       // PostgreSQL
  bool supportsPostgresExternalRoutine = false;  // PostgreSQL family: LANGUAGE c/internal/external + AS 'obj_file' [, 'link_symbol']
  bool supportsPostgresCorpusAttributes = false; // PostgreSQL family: LEAKPROOF/PARALLEL/COST/ROWS/SUPPORT/SET
  bool usesDialectDdlFunctions = false;          // Cassandra CQL: CREATE FUNCTION handled by frontend DDL
  bool isExactMySqlProfile = false;
  bool isExactPostgresProfile = false;
  bool isExactOracleProfile = false;
  bool supportsOpenGaussPlSqlCompat = false;
  bool supportsOracleCompatCollections = false;
  bool supportsOracleCompatCollectionIntIndex = false;
  bool supportsOracleCompatForall = false;
  bool supportsOracleCompatBulkForallProfile = false;
  bool supportsOracleCompatBulkSelect = false;
  bool supportsPostgresSingularReturn = false;
  bool supportsOpenGaussRoutineAttributes = false;
};

/**
 * Reference dialect selector for routine-layer engines not included in
 * CoreReferenceEngine (Firebird PSQL).
 */
Dialect firebirdRoutineDialect() noexcept;

DialectRoutineTraits dialectRoutineTraits(DialectProfile profile) noexcept;
DialectRoutineTraits dialectRoutineTraits(Dialect dialect) noexcept;

} // namespace quesail::sql::compiler
