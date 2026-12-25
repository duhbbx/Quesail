#include "optimizer_internal.hpp"
#include "quesail/sql/optimizer/rex_lowering.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include <algorithm>
#include <charconv>
#include <stdexcept>

namespace quesail::sql::optimizer {

std::string uppercase(std::string value) {
  for (auto &c : value)
    if (c >= 'a' && c <= 'z')
      c -= 32;
  return value;
}

const std::shared_ptr<const compiler::TableDefinition> &sourceDefinition(
    const compiler::ModelTable &table) {
  if (table.rowMatch) return table.matchInput;
  if (table.pivot) return table.pivotInput;
  if (table.unpivot) return table.unpivotInput;
  return table.definition;
}

const compiler::ModelSelect &modelQuery(const LogicalPlan &plan,
                                        compiler::QueryId id) {
  if (!id || id > plan.program.queries.size())
    throw std::out_of_range("invalid optimizer query reference");
  return plan.program.queries[id - 1];
}

const compiler::ModelExpression &modelExpression(const LogicalPlan &plan,
                                                 ExpressionRef ref) {
  const auto &q = modelQuery(plan, ref.query);
  if (!ref.expression || ref.expression >= q.expressions.size())
    throw std::out_of_range("invalid optimizer expression reference");
  return q.expressions[ref.expression];
}

namespace {

std::optional<ColumnRef> resolveColumnImpl(const LogicalPlan &plan,
                                           ExpressionRef ref,
                                           std::size_t depth) {
  if (depth > 64)
    return {};
  const auto &q = modelQuery(plan, ref.query);
  const auto &e = modelExpression(plan, ref);
  if (e.localSymbol)
    return {};
  if (e.outputColumn && *e.outputColumn < q.projections.size()) {
    const auto &projection = q.projections[*e.outputColumn];
    const auto &value = q.expressions.at(projection.expression);
    auto col = resolveColumnImpl(plan, {q.id, projection.expression}, depth + 1);
    ColumnRef output =
        col.value_or(ColumnRef{q.id, std::size_t(-1), "expression"});
    if (!projection.alias.empty())
      output.name = projection.alias;
    else if (!value.name.empty())
      output.name = value.name.back();
    return output;
  }
  if (e.kind != compiler::ModelExprKind::Name)
    return {};
  if (e.binding) {
    const auto &owner = modelQuery(plan, e.binding->scope);
    if (e.binding->table < owner.tables.size()) {
      const auto &t = owner.tables[e.binding->table];
      if (t.definition && e.binding->column < t.definition->columns.size())
        return ColumnRef{owner.id, e.binding->table,
                         t.definition->columns[e.binding->column].name};
    }
  }
  if (e.name.size() > 1)
    for (std::size_t i = 0; i < q.tables.size(); ++i) {
      const auto &t = q.tables[i];
      if (t.alias == e.name[e.name.size() - 2] ||
          (t.alias.empty() && !t.name.empty() &&
           t.name.back() == e.name[e.name.size() - 2]))
        return ColumnRef{q.id, i, e.name.back()};
    }
  if (e.name.size() == 1 && q.tables.size() == 1)
    return ColumnRef{q.id, 0, e.name[0]};
  return {};
}

} // namespace

std::optional<ColumnRef> resolveModelColumn(const LogicalPlan &plan,
                                             ExpressionRef ref) {
  return resolveColumnImpl(plan, ref, 0);
}

std::optional<ColumnRef> resolveColumn(const LogicalPlan &plan, RexId id) {
  const auto &n = plan.rex.get(id);
  if (n.modelRef.query) return resolveColumnImpl(plan, n.modelRef, 0);
  return n.column;
}

std::optional<ColumnRef> scopedBoundColumn(const LogicalPlan &plan,
                                           RexId id,
                                           compiler::QueryId scope) {
  const auto ref = plan.rex.get(id).modelRef;
  if (!ref.query) return {};
  const auto &expression = modelExpression(plan, ref);
  if (expression.kind != compiler::ModelExprKind::Name || expression.localSymbol ||
      expression.outputColumn || !expression.binding ||
      !expression.extraOrEmpty().coalescedBindings.empty() ||
      expression.binding->scope != scope)
    return {};
  const auto &query = modelQuery(plan, scope);
  const auto &binding = *expression.binding;
  if (binding.table >= query.tables.size()) return {};
  const auto &definition = query.tables[binding.table].definition;
  if (!definition || binding.column >= definition->columns.size()) return {};
  return ColumnRef{scope, binding.table, definition->columns[binding.column].name};
}

std::optional<ColumnRef> scopedScalarColumn(const LogicalPlan &plan,
                                            RexId id,
                                            compiler::QueryId scope) {
  const auto ref = plan.rex.get(id).modelRef;
  if (!ref.query) return {};
  using compiler::TypeFamily;
  const auto &type = plan.program.types.get(modelExpression(plan, ref).sqlType);
  if (type.family == TypeFamily::Unknown || type.family == TypeFamily::Null ||
      type.arrayDimensions || type.sqliteAffinity || !type.opaqueName.empty())
    return {};
  return scopedBoundColumn(plan, id, scope);
}

std::optional<ColumnRef> boundScalarColumn(const LogicalPlan &plan, RexId id) {
  const auto ref = plan.rex.get(id).modelRef;
  if (!ref.query) return {};
  return scopedScalarColumn(plan, id, ref.query);
}

bool sameIntegerType(const LogicalPlan &plan, RexId left, RexId right) {
  const auto lr = plan.rex.get(left).modelRef;
  const auto rr = plan.rex.get(right).modelRef;
  if (!lr.query || !rr.query) return false;
  const auto &leftType = plan.program.types.get(modelExpression(plan, lr).sqlType);
  const auto &rightType = plan.program.types.get(modelExpression(plan, rr).sqlType);
  using compiler::TypeFamily;
  return leftType.family == TypeFamily::Integer && rightType.family == TypeFamily::Integer &&
         leftType.bits && leftType.bits == rightType.bits && leftType.unsignedInteger &&
         leftType.unsignedInteger == rightType.unsignedInteger &&
         leftType.flavor == rightType.flavor;
}

std::optional<int> signedIntegerBits(const compiler::SqlType &type) {
  if (type.family == compiler::TypeFamily::Integer && type.unsignedInteger == false &&
      (type.bits == 16 || type.bits == 32 || type.bits == 64) && type.flavor.empty() &&
      type.opaqueName.empty() && !type.arrayDimensions && !type.sqliteAffinity)
    return type.bits;
  return {};
}

std::optional<std::pair<int, int>> boundedPostgresNumeric(const compiler::SqlType &type) {
  if (type.family == compiler::TypeFamily::Decimal && type.precision && type.scale &&
      *type.precision >= 1 && *type.precision <= 1000 && *type.scale >= -1000 &&
      *type.scale <= 1000 && !type.arrayDimensions && !type.sqliteAffinity &&
      type.opaqueName.empty() && type.flavor.empty() && type.unsignedInteger != true)
    return std::pair{*type.precision, *type.scale};
  return {};
}

bool identicalPostgresUnionTypes(const compiler::SqlType &left, const compiler::SqlType &right) {
  using compiler::TypeFamily;
  if (left.arrayDimensions || left.sqliteAffinity || !left.opaqueName.empty() ||
      !left.opaqueArguments.empty() || !left.opaqueModifiers.empty()) return false;
  const auto supported = [&] {
    switch (left.family) {
    case TypeFamily::Integer: return signedIntegerBits(left).has_value();
    case TypeFamily::Decimal: return boundedPostgresNumeric(left).has_value();
    case TypeFamily::Boolean:
    case TypeFamily::Date:
    case TypeFamily::Timestamp:
      return left.flavor.empty();
    case TypeFamily::String: return left.flavor == "TEXT";
    case TypeFamily::Character: return left.flavor.empty();
    case TypeFamily::VarCharacter: return left.flavor.empty() || left.flavor == "TEXT";
    default: return false;
    }
  };
  if (!supported()) return false;
  if (left.nullability == right.nullability) return left == right;
  auto normalized = left;
  normalized.nullability = right.nullability;
  return normalized == right;
}

std::optional<std::int64_t> exactIntegerLiteral(const LogicalPlan &plan, RexId id) {
  const auto &rn = plan.rex.get(id);
  if (rn.kind == RexKind::Int64 && !rn.modelRef.query) return rn.intValue;
  const auto ref = rn.modelRef;
  if (!ref.query) return rn.kind == RexKind::Int64 ? std::optional<std::int64_t>{rn.intValue} : std::nullopt;
  using compiler::ModelExprKind;
  const auto &expression = modelExpression(plan, ref);
  const auto *number = &expression;
  bool negative = false;
  if (expression.kind == ModelExprKind::Unary && expression.operands.size() == 1 &&
      (expression.value == "+" || expression.value == "-")) {
    negative = expression.value == "-";
    number = &modelExpression(plan, {ref.query, expression.operands.front()});
  }
  if (number->kind != ModelExprKind::Number || number->value.empty() || number->value.size() > 32 ||
      number->value.find_first_not_of("0123456789") != std::string::npos)
    return {};
  std::uint64_t magnitude = 0;
  const auto end = number->value.data() + number->value.size();
  const auto converted = std::from_chars(number->value.data(), end, magnitude);
  if (converted.ec != std::errc{} || converted.ptr != end) return {};
  if (negative && magnitude == std::uint64_t(INT64_MAX) + 1) return INT64_MIN;
  if (magnitude > std::uint64_t(INT64_MAX)) return {};
  return negative ? -static_cast<std::int64_t>(magnitude) : static_cast<std::int64_t>(magnitude);
}

bool postgresOperatorsUnshadowed(const LogicalPlan &plan, compiler::QueryId query) {
  if (!query || query > plan.program.queries.size()) return false;
  return nativePostgres(plan.program.sourceProfile()) &&
      compiler::postgresCatalogOperatorsFirst(modelQuery(plan, query).context);
}

} // namespace quesail::sql::optimizer
