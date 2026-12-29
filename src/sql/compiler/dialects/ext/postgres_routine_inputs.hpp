#pragma once

#include "parser.hpp"

namespace quesail::sql::compiler {

// HighGo's PostgreSQL frontend retains a distinct extension through
// lowering. Its MySQL compatibility frontend does not use PG identities.
inline bool postgresRoutineIdentities(Dialect dialect, SqlExtension extension) {
  return dialect == Dialect::PostgreSQL &&
         (extension == SqlExtension::None || extension == SqlExtension::HighGo);
}

// A deliberately narrow set of native identities shared by script declarations
// and catalog format_type names. Empty means that identity is not proven.
// In particular, equal broad ValueTypes cannot identify domain or array types.
inline std::string_view postgresRoutineInputName(std::string_view name) {
  if (name.empty() || name.size() > 32) return {};
  const auto type = asciiUpper(name);
  if (type == "DATE") return "date";
  if (type == "TEXT") return "text";
  if (type == "BYTEA") return "bytea";
  if (type == "INT" || type == "INT4" || type == "INTEGER") return "integer";
  if (type == "INT2" || type == "SMALLINT") return "smallint";
  if (type == "INT8" || type == "BIGINT") return "bigint";
  if (type == "NUMERIC" || type == "DECIMAL") return "numeric";
  if (type == "BOOL" || type == "BOOLEAN") return "boolean";
  if (type == "VARCHAR" || type == "CHARACTER VARYING") return "varchar";
  return {};
}

inline std::string_view postgresRoutineInputName(const BasicTypeSpec<std::vector<std::string>> &type) {
  if (type.anchor != TypeAnchor::None || type.arrayDimensions || !type.modifiers.empty() ||
      !(type.name.size() == 1 || (type.name.size() == 2 && type.name.front() == "pg_catalog")))
    return {};
  for (bool quoted : type.nameQuoted)
    if (quoted) return {};
  return postgresRoutineInputName(type.name.back());
}

// All elements refer to stable native spelling literals above. Only compare
// complete signatures. Argument names and defaults do not change identity.
using PostgresRoutineInputs = std::vector<std::string_view>;
inline std::optional<PostgresRoutineInputs> postgresRoutineInputs(const RoutineDefinition &routine) {
  // Catalogs may omit the formal vector for a genuine zero-argument routine.
  if (!routine.minArguments && !routine.maxArguments && !routine.variadic &&
      (!routine.parameters || routine.parameters->empty())) return PostgresRoutineInputs{};
  if (routine.procedure || routine.variadic || !routine.parameters ||
      routine.parameters->size() != routine.maxArguments || routine.maxArguments > 100)
    return {};
  PostgresRoutineInputs inputs;
  inputs.reserve(routine.maxArguments);
  for (const auto &formal : *routine.parameters) {
    if (formal.outputOnly || formal.variadic) return {};
    const auto name = postgresRoutineInputName(formal.typeName);
    if (name.empty()) return {};
    inputs.push_back(name);
  }
  return inputs;
}

} // namespace quesail::sql::compiler
