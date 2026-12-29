// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/lexer_bridge.hpp"
#include <cstddef>

namespace quesail::sql::compiler::lexer_bridge {

DialectProfile profileForLegacyDialectOrdinal(std::size_t ordinal) noexcept {
  using D = Dialect;
  using E = SqlExtension;
  // Exact ordinal mapping for all 34 enumerators of quesail::sql::Dialect
  // (include/quesail/sql.hpp). Verified by tests/sql/lexer_convergence_test.cpp.
  switch (ordinal) {
  case 0:  return {D::SQLite, E::None};         // SQLite
  case 1:  return {D::MySQL, E::None};          // MySQL
  case 2:  return {D::PostgreSQL, E::None};     // PostgreSQL
  case 3:  return {D::Oracle, E::None};         // Oracle
  case 4:  return {D::SQLServer, E::None};      // SQLServer
  case 5:  return {D::Firebird, E::None};       // Firebird
  case 6:  return {D::Trino, E::None};          // Trino
  case 7:  return {D::SparkSql, E::None};       // SparkSql
  case 8:  return {D::GoogleSql, E::None};      // GoogleSql
  case 9:  return {D::Databend, E::None};       // Databend
  case 10: return {D::Snowflake, E::None};      // Snowflake
  case 11: return {D::Impala, E::None};         // Impala
  case 12: return {D::Dremio, E::None};         // Dremio
  case 13: return {D::Kylin, E::None};          // Kylin
  case 14: return {D::SapHana, E::None};        // SapHana
  case 15: return {D::Phoenix, E::None};        // Phoenix
  case 16: return {D::Informix, E::None};       // Informix
  case 17: return {D::Vertica, E::None};        // Vertica
  case 18: return {D::Teradata, E::None};       // Teradata
  case 19: return {D::Exasol, E::None};         // Exasol
  case 20: return {D::QuestDb, E::None};        // QuestDb
  case 21: return {D::InfluxDb3, E::None};      // InfluxDb3
  case 22: return {D::CnosDb, E::None};         // CnosDb
  case 23: return {D::Tdengine, E::None};       // Tdengine
  case 24: return {D::IoTDbTable, E::None};     // IoTDbTable
  case 25: return {D::Access, E::None};         // Access
  case 26: return {D::Iris, E::None};           // InterSystems
  case 27: return {D::IoTDbTree, E::None};      // IoTDbTree
  case 28: return {D::H2, E::None};             // H2
  case 29: return {D::H2, E::H2MsSqlServer};    // H2MsSqlServer
  case 30: return {D::HsqlDb, E::None};         // HsqlDb
  case 31: return {D::PostgreSQL, E::CockroachDb}; // CockroachDb
  case 32: return {D::MySQL, E::ClickHouse};    // ClickHouse
  case 33: return {D::Cassandra, E::None};      // Cassandra
  default: return {D::PostgreSQL, E::None};
  }
}

SingleStatementLexPolicy singleStatementLexPolicy(DialectProfile profile) noexcept {
  SingleStatementLexPolicy policy;
  policy.usesCompoundBlock =
      (profile.dialect == Dialect::SparkSql || profile.dialect == Dialect::Firebird);
  policy.usesMultiStatementSplitter = (profile.dialect == Dialect::Cassandra);
  policy.rejectsExecutableBangComment =
      (profile.dialect == Dialect::MySQL && profile.extension != SqlExtension::ClickHouse);
  return policy;
}

} // namespace quesail::sql::compiler::lexer_bridge
