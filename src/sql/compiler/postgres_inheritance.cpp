#include "parser.hpp"

#include <algorithm>
#include <set>
#include <unordered_map>

namespace quesail::sql::compiler {

void Parser::postgresInheritanceClause(ModelDdl &ddl) {
  const auto begin = current().range.begin;
  expect("INHERITS");
  expect("(");
  auto inheritance = std::make_shared<BasicPgInheritance<std::vector<std::string>>>();
  do {
    syntaxNode();
    if (inheritance->parents.size() >= context_.options.limits.columnsPerQuery)
      fail("PostgreSQL inheritance parent list exceeds the analysis budget", DiagnosticCode::ResourceLimit);
    const auto parent = referencedName(NameCompletionKind::Table);
    if (parent.size() > 2) fail("inheritance parents allow at most one schema qualifier");
    const SourceRange origin{parent.front().range.begin, parent.back().range.end};
    inheritance->parents.push_back({canon(parent), origin});
  } while (eat(","));
  expect(")");
  inheritance->origin = {begin, previous().range.end};
  if (cstRecorder_ && inheritance->origin.end > inheritance->origin.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::DialectClause, inheritance->origin);
  ddl.postgresInheritance = std::move(inheritance);
}

namespace {
bool conflicts(const ColumnDefinition &left, const ColumnDefinition &right) {
  if (!left.sqlType || !right.sqlType)
    return left.type != ValueType::Unknown && right.type != ValueType::Unknown && left.type != right.type;
  const auto &a = *left.sqlType, &b = *right.sqlType;
  if (a.family == TypeFamily::Unknown || b.family == TypeFamily::Unknown)
    return !a.opaqueName.empty() && !b.opaqueName.empty() && a.opaqueName.back() != b.opaqueName.back();
  return a.family != b.family || bool(a.arrayDimensions) != bool(b.arrayDimensions) ||
         (a.bits && b.bits && a.bits != b.bits) || (a.length && b.length && a.length != b.length) ||
         (a.precision && b.precision && a.precision != b.precision) ||
         (a.scale && b.scale && a.scale != b.scale) ||
         (a.timeZone != TimeZoneKind::Unknown && b.timeZone != TimeZoneKind::Unknown && a.timeZone != b.timeZone);
}

std::optional<Diagnostic> mergeDefinition(ColumnDefinition &prior, const ColumnDefinition &value,
                                          SourceRange origin, bool local) {
  if (conflicts(prior, value))
    return Diagnostic{DiagnosticCode::InvalidQueryShape, origin,
                      "inherited column has incompatible definitions: " + value.name};
  const bool notNull = prior.nonNullKnown || value.nonNullKnown;
  if (local) prior = value;
  prior.nonNullKnown = notNull;
  if (notNull && prior.sqlType && prior.sqlType->nullability != Nullability::NotNull) {
    auto type = *prior.sqlType;
    type.nullability = Nullability::NotNull;
    prior.sqlType = std::make_shared<const SqlType>(std::move(type));
  }
  return {};
}
} // namespace

std::optional<Diagnostic> propagatePostgresColumnAddition(TableDefinition &child, const TableDefinition &parent,
                                                          std::size_t previousWidth, SourceRange origin) {
  // CREATE TABLE INHERITS places inherited fields first. A later ADD
  // appends instead, or merges with a compatible local column in place.
  std::unordered_map<std::string, std::size_t> positions;
  for (std::size_t i = 0; i < child.columns.size(); ++i) positions.emplace(child.columns[i].name, i);
  for (auto i = previousWidth; i < parent.columns.size(); ++i) {
    const auto &value = parent.columns[i];
    const auto [where, inserted] = positions.emplace(value.name, child.columns.size());
    if (inserted) {
      if (child.columns.size() >= 8192)
        return Diagnostic{DiagnosticCode::ResourceLimit, origin, "PostgreSQL inheritance exceeds the column budget"};
      child.columns.push_back(value);
    } else if (auto error = mergeDefinition(child.columns[where->second], value, origin, false)) {
      return error;
    }
  }
  return {};
}

std::optional<Diagnostic> propagatePostgresColumnRename(TableDefinition &child, const std::string &from,
                                                        const std::string &to, SourceRange origin) {
  auto field = child.columns.end();
  for (auto i = child.columns.begin(); i != child.columns.end(); ++i) {
    if (i->name == from) field = i;
    else if (i->name == to)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, origin, "renamed inherited column already exists: " + to};
  }
  if (field == child.columns.end()) {
    if (child.complete)
      return Diagnostic{DiagnosticCode::UnknownColumn, origin, "inherited column not found: " + from};
    child.columns.push_back({to});
  } else field->name = to;
  const auto rename = [&](std::vector<std::string> &fields) {
    std::replace(fields.begin(), fields.end(), from, to);
  };
  rename(child.primaryKey);
  for (auto &key : child.strictUniqueKeys) rename(key);
  if (child.postgresTemporalKeys) {
    auto keys = std::make_shared<std::vector<PostgresTemporalKeyDefinition>>(*child.postgresTemporalKeys);
    for (auto &key : *keys) rename(key.columns);
    child.postgresTemporalKeys = std::move(keys);
  }
  return {};
}

std::optional<Diagnostic> mergePostgresInheritedColumns(TableDefinition &child,
    const BasicPgInheritance<std::vector<std::string>> &inheritance,
    const CatalogSnapshot *catalog, const NameResolutionContext &names,
    const std::function<void()> &check) {
  const auto reject = [](DiagnosticCode code, SourceRange origin, std::string message) {
    return Diagnostic{code, origin, std::move(message)};
  };
  std::set<std::vector<std::string>> visited;
  std::unordered_map<std::string, std::size_t> positions;
  std::vector<ColumnDefinition> columns;
  std::vector<std::uint64_t> parentIds;
  bool complete = child.complete, arityKnown = child.arityKnown;
  const auto merge = [&](const ColumnDefinition &value, SourceRange origin, bool local) -> std::optional<Diagnostic> {
    if (check) check();
    const auto [position, inserted] = positions.emplace(value.name, columns.size());
    if (inserted) {
      if (columns.size() == 8192)
        return reject(DiagnosticCode::ResourceLimit, origin, "PostgreSQL inheritance exceeds the column budget");
      columns.push_back(value);
    } else {
      return mergeDefinition(columns[position->second], value, origin, local);
    }
    return {};
  };
  for (const auto &source : inheritance.parents) {
    if (check) check();
    const auto parent = catalog ? catalog->findTable(names, source.name) : std::nullopt;
    const auto identity = parent ? std::vector<std::string>{parent->database, parent->schema, parent->name} : source.name;
    if (!visited.insert(identity).second)
      return reject(DiagnosticCode::InvalidQueryShape, source.origin, "PostgreSQL inheritance parent is listed more than once");
    if (!parent) {
      if (catalog && catalog->tableLookupComplete(names, source.name))
        return reject(DiagnosticCode::UnknownTable, source.origin, "PostgreSQL inheritance parent was not found");
      complete = arityKnown = false;
      continue;
    }
    if (parent->kindKnown && parent->kind != ObjectKind::Table)
      return reject(DiagnosticCode::InvalidQueryShape, source.origin, "an inheritance parent must be a table or foreign table");
    if (parent->postgresPartitionStrategy.value_or(PgPartitionStrategy::Unpartitioned) != PgPartitionStrategy::Unpartitioned ||
        parent->postgresPartitionChild == true)
      return reject(DiagnosticCode::InvalidQueryShape, source.origin, "a partitioned table or partition cannot be an inheritance parent");
    if (parent->sessionTemporary && !child.sessionTemporary)
      return reject(DiagnosticCode::InvalidQueryShape, source.origin, "a permanent table cannot inherit a temporary table");
    if (parent->postgresTableIdentity) parentIds.push_back(parent->postgresTableIdentity);
    complete &= parent->complete;
    arityKnown &= parent->arityKnown;
    for (const auto &column : parent->columns)
      if (auto error = merge(column, source.origin, false)) return error;
  }
  for (const auto &column : child.columns)
    if (auto error = merge(column, inheritance.origin, true)) return error;
  child.columns = std::move(columns);
  child.complete = complete;
  child.arityKnown = arityKnown;
  if (!parentIds.empty()) child.postgresInheritedParents = std::make_shared<const std::vector<std::uint64_t>>(std::move(parentIds));
  return {};
}

} // namespace quesail::sql::compiler
