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

// A LEFT join cannot null-extend its left subtree by itself. An enclosing
// join can still do so. Row locks and recursive references need the same
// per-input fact, including through parenthesized joins.
template<class CheckStop>
std::vector<bool> nullableJoinInputs(const ModelStatement &query, CheckStop check) {
  std::vector<bool> nullable(query.tables.size());
  if (!query.from) return nullable;
  std::vector<std::pair<RelationId, bool>> pending{{query.from, false}};
  while (!pending.empty()) {
    check();
    const auto [id, outer] = pending.back();
    pending.pop_back();
    const auto &relation = query.relations.at(id - 1);
    if (!relation.left && !relation.right) {
      nullable.at(relation.table) = outer;
    } else {
      pending.emplace_back(relation.left, outer || relation.join == JoinKind::Right || relation.join == JoinKind::Full);
      pending.emplace_back(relation.right, outer || relation.join == JoinKind::Left || relation.join == JoinKind::Full);
    }
  }
  return nullable;
}

// A Trino column can qualify its source by a suffix of catalog.schema.table.
// Written parts win over defaults. A CTE or alias exposes only its local name.
// Only compare the qualifier, even when the caller passes a trailing column.
template <class Equal>
bool matchesTrinoTablePath(const ModelTable &table, const NameResolutionContext &context,
                           const std::vector<std::string> &parts, std::size_t count, Equal equal) {
  if (count < 2 || count > 3 || count > parts.size() || !table.alias.empty() ||
      table.name.empty() || table.name.size() > 3 || table.query || table.pseudo || table.trinoUnnest)
    return false;
  if (!equal(parts[count - 1], table.name.back())) return false;
  const auto &schema = table.name.size() >= 2 ? table.name[table.name.size() - 2] :
                       table.definition ? table.definition->schema : context.schema;
  if (schema.empty() || !equal(parts[count - 2], schema)) return false;
  if (count == 2) return true;
  const auto &catalog = table.name.size() == 3 ? table.name.front() :
                        table.definition ? table.definition->database : context.database;
  return !catalog.empty() && equal(parts.front(), catalog);
}

// Catalog and database are distinct even if either identifier contains
// dots. A derived table or an explicit alias hides the physical path.
struct OlapTablePath {
  std::string_view catalog, database;
};
inline OlapTablePath olapTablePath(const ModelTable &table, const NameResolutionContext *scope = nullptr) {
  if (!table.alias.empty() || table.name.empty() || table.query || table.pseudo ||
      table.jsonTable || table.name.size() > 3) return {};
  if (table.name.size() == 3) return {table.name.front(), table.name[1]};
  OlapTablePath result;
  const bool separate = scope && scope->separateMySqlSchema;
  if (table.definition) {
    const auto &definition = *table.definition;
    if (separate) result.catalog = definition.database;
    result.database = definition.schema.empty() && !separate ? definition.database : definition.schema;
  }
  // USE and SWITCH establish a namespace even while table metadata is
  // pending. Fill only missing qualifiers; never infer a missing table.
  if (scope) {
    if (separate && result.catalog.empty()) result.catalog = scope->database;
    if (result.database.empty()) result.database = separate ? scope->schema : scope->database;
  }
  if (table.name.size() == 2) result.database = table.name.front();
  return result;
}

// Only unaliased base tables can be disambiguated by their namespace.
// For a short FROM name rely on the resolved table, not a guessed search path.
inline std::string_view baseTableOwner(Dialect dialect, SqlExtension extension,
                                       const ModelTable &table) {
  if (isOlapExtension(extension)) return olapTablePath(table).database;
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
