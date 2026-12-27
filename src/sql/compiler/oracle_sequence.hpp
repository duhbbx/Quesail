#pragma once
#include "quesail/sql/compiler/operator_catalog.hpp"

namespace quesail::sql::compiler::detail {
inline bool oracleSequenceProfile(DialectProfile profile) {
  return profile.dialect == Dialect::Oracle &&
         (profile.extension == SqlExtension::None || profile.extension == SqlExtension::OceanBaseOracle ||
          profile.extension == SqlExtension::Dameng);
}

template <typename StatementType>
bool oracleSequenceSource(const StatementType &statement) {
  return (statement.kind == StatementKind::Insert && !statement.ext().oracleMultiInsert) ||
         (statement.kind == StatementKind::Create && statement.ddl &&
          (statement.ddl->object == ObjectKind::Table || statement.ddl->object == ObjectKind::MaterializedView));
}

// Sequence access changes session state. Use the same expression-level
// allowlist for name completion and for validating the lowered query.
template <typename Stop>
std::vector<bool> oracleSequenceSlots(const ModelStatement &query, bool allowProjection,
                                      const LanguageOptions &options, Stop stop) {
  std::vector<bool> allowed(query.expressions.size());
  std::vector<ExprId> roots;
  const auto assignments = [&](const auto &items) {
    for (const auto &assignment : items) roots.push_back(assignment.value);
  };
  const bool selectProjection = query.kind == StatementKind::Select && allowProjection && !query.distinct &&
      !query.setOperation && !query.groupByAll && query.groupBy.empty() && query.groupingSets.empty() &&
      !query.having && query.orderBy.empty() && query.limitSyntax == LimitSyntax::None;
  if (selectProjection) {
    const auto features = inspectQueryFeatures(query, Dialect::Oracle, options.limits.nodes, options.shouldStop);
    stop();
    if (features && !features->aggregate)
      for (const auto &projection : query.projections) roots.push_back(projection.expression);
  }
  if (query.kind == StatementKind::Insert)
    for (const auto &row : query.rows) roots.insert(roots.end(), row.begin(), row.end());
  if (query.ext().oracleMultiInsert)
    for (const auto &branch : query.ext().oracleMultiInsert->branches)
      for (const auto &target : branch.targets)
        roots.insert(roots.end(), target.values.begin(), target.values.end());
  if (query.kind == StatementKind::Update) assignments(query.assignments);
  for (const auto &clause : query.mergeClauses) {
    assignments(clause.assignments);
    roots.insert(roots.end(), clause.values.begin(), clause.values.end());
  }
  if (query.ddl && query.ddl->object == ObjectKind::Table) {
    for (const auto &column : query.ddl->definitions) roots.push_back(column.defaultValue);
    for (const auto &action : query.ddl->actions) {
      if (action.column) roots.push_back(action.column->defaultValue);
      if (action.kind == AlterKind::SetDefault) roots.push_back(action.value);
    }
  }
  while (!roots.empty()) {
    stop();
    const auto id = roots.back();
    roots.pop_back();
    if (!id || allowed[id]) continue;
    const auto &expression = query.expressions.at(id);
    allowed[id] = true;
    if (expression.kind != ExprKind::Window && callKind(expression, Dialect::Oracle) != RoutineKind::Aggregate)
      roots.insert(roots.end(), expression.operands.begin(), expression.operands.end());
  }
  return allowed;
}
} // namespace quesail::sql::compiler::detail
