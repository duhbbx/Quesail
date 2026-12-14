#pragma once
#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler::detail {
// Canonicalization handles unquoted spelling. These dialects also compare
// query-local names (including delimited ones) without ASCII case distinctions.
// Catalog-specific collation and the spelling used for insertion stay separate.
constexpr bool foldQueryNames(Dialect dialect, SqlExtension extension) {
  return dialect == Dialect::SQLite || dialect == Dialect::Trino ||
         dialect == Dialect::GoogleSql || dialect == Dialect::SparkSql ||
         extension == SqlExtension::DuckDb || caseInsensitiveIdentifiers(dialect);
}

// The syntax flag records the literal WITH RECURSIVE spelling, not whether
// a UNION step can read the working table. Keep the two separate for printing.
constexpr bool allowsRecursiveStep(Dialect dialect, SqlExtension extension, bool recursiveWith,
                                   bool namedColumns, const SetOperation &set) {
  if (set.kind != SetKind::Union) return false;
  if (recursiveWith) return true;
  if (extension != SqlExtension::None) return false;
  return dialect == Dialect::SQLite ||
         (set.all && (dialect == Dialect::SQLServer || (dialect == Dialect::Oracle && namedColumns)));
}

// Only unaliased base tables can be disambiguated by their namespace.
// For a short FROM name rely on the resolved table, not a guessed search path.
inline std::string_view baseTableOwner(Dialect dialect, SqlExtension extension,
                                       const ModelTable &table) {
  if ((extension != SqlExtension::None && extension != SqlExtension::HighGoMySql) ||
      !(isMySqlDialect(dialect) || dialect == Dialect::PostgreSQL ||
        dialect == Dialect::SQLite || dialect == Dialect::Oracle) ||
      (dialect == Dialect::Oracle && (extension != SqlExtension::None || table.oracleDatabaseLink ||
                                      table.oracleSynonym != OracleSynonymResolution::None)) ||
      !table.alias.empty() || table.name.empty() || table.query || table.pseudo ||
      table.postgresTableFunction || table.sqliteJsonWalk || table.jsonTable)
    return {};
  if (table.name.size() == 2) return table.name.front();
  if (table.name.size() != 1 || !table.definition) return {};
  return isMySqlDialect(dialect) && extension != SqlExtension::HighGoMySql
      ? table.definition->database : table.definition->schema;
}
} // namespace quesail::sql::compiler::detail
