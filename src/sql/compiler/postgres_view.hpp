#pragma once

#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include <algorithm>
#include <charconv>
#include <unordered_set>

namespace quesail::sql::compiler {

// PostgreSQL labels an unaliased target from its syntax, before any cast
// folding. Built-in type keywords have already been translated by the server
// grammar at that point. Qualified and quoted names bypass that translation.
inline std::string postgresCastLabel(const BasicTypeSpec<std::vector<std::string>> &type) {
  if (type.name.empty()) return {};
  if (type.name.size() > 1 || (!type.nameQuoted.empty() && type.nameQuoted.back()))
    return type.name.back();
  auto label = canonicalIdentifier(Dialect::PostgreSQL, type.name.back(), false);
  const auto has = [&](std::string_view modifier) {
    return std::find(type.modifiers.begin(), type.modifiers.end(), modifier) != type.modifiers.end();
  };
  if (label == "smallint") return "int2";
  if (label == "int" || label == "integer") return "int4";
  if (label == "bigint") return "int8";
  if (label == "real") return "float4";
  if (label == "double" && has("PRECISION")) return "float8";
  if (label == "float") {
    if (type.arguments.empty()) return "float8";
    if (type.arguments.size() != 1 || type.arguments.front().kind != TokenKind::Number) return {};
    const auto &digits = type.arguments.front().value;
    const auto *end = digits.data() + digits.size();
    unsigned bits = 0;
    const auto parsed = std::from_chars(digits.data(), end, bits);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !bits || bits > 53) return {};
    return bits <= 24 ? "float4" : "float8";
  }
  if (label == "boolean") return "bool";
  if (label == "decimal" || label == "dec") return "numeric";
  if (label == "character" || label == "char" || label == "nchar")
    return has("VARYING") ? "varchar" : "bpchar";
  if (label == "bit" && has("VARYING")) return "varbit";
  if ((label == "time" || label == "timestamp") && has("WITH TIME ZONE")) return label + "tz";
  return label;
}

inline std::string postgresOutputLabel(const ModelStatement &query, const ModelExpression &field,
                                       bool modernExtract) {
  // A column or function label wins over an enclosing CAST or CASE.
  // Otherwise the outermost weak label wins. Scalar subqueries supply a
  // strong name only after their own projection shape has been resolved.
  const auto *expr = &field;
  const ModelExpression *weak = nullptr;
  for (;;) {
    switch (expr->kind) {
    case ExprKind::Name: case ExprKind::Call: case ExprKind::PostgresCompositeField:
      return expr->name.empty() ? std::string{} : expr->name.back();
    case ExprKind::Case:
      if (!weak) weak = expr;
      if (expr->operands.empty() || expr->extraOrEmpty().implicitCaseElse) break;
      expr = &query.expressions.at(expr->operands.back());
      continue;
    case ExprKind::Cast: case ExprKind::Collate: case ExprKind::Subscript:
    case ExprKind::Window: case ExprKind::AggregateFilter:
      if (!weak && expr->kind == ExprKind::Cast) weak = expr;
      if (expr->operands.empty()) return {};
      expr = &query.expressions.at(expr->operands.front());
      continue;
    case ExprKind::TypedLiteral: case ExprKind::Interval:
      if (!weak) weak = expr;
      break;
    case ExprKind::Subquery: {
      const auto found = query.ext().postgresScalarLabels.find(expr->query);
      return found == query.ext().postgresScalarLabels.end() ? std::string{} : found->second;
    }
    case ExprKind::Exists: return "exists";
    case ExprKind::ArrayConstructor: return "array";
    case ExprKind::Row: return "row";
    case ExprKind::AtTimeZone: return "timezone";
    case ExprKind::PostgresSubstring: return "substring";
    case ExprKind::MergeAction: return "merge_action";
    case ExprKind::Extract: return modernExtract ? "extract" : "date_part";
    case ExprKind::SqlTrim:
      return expr->value == "LEADING" ? "ltrim" : expr->value == "TRAILING" ? "rtrim" : "btrim";
    case ExprKind::Boolean: case ExprKind::String: case ExprKind::Number: case ExprKind::BinaryLiteral:
    case ExprKind::Null: case ExprKind::Parameter: case ExprKind::Unary: case ExprKind::Binary:
    case ExprKind::In: case ExprKind::Between: case ExprKind::IsNull: case ExprKind::TruthTest:
      break;
    default: return {};
    }
    if (!weak) return "?column?";
    if (weak->kind == ExprKind::Case) return "case";
    if (weak->kind == ExprKind::Interval) return "interval";
    return weak->castType ? postgresCastLabel(*weak->castType) : std::string{};
  }
}

// Keep implicit expression labels separate from written AS aliases. They
// participate in bare ORDER BY/GROUP BY lookups but must not be printed as
// user syntax. Simple columns also compete with explicit aliases.
template<class CheckStop>
std::vector<std::string> postgresExpressionLabels(const ModelStatement &query, bool modernExtract,
                                                  CheckStop check) {
  std::vector<std::string> labels(query.projections.size());
  for (std::size_t i = 0; i < labels.size(); ++i) {
    check();
    const auto &target = query.projections[i];
    if (!target.alias.empty() || target.compositeFields) continue;
    const auto &expr = query.expressions.at(target.expression);
    if (expr.kind != ExprKind::Star)
      labels[i] = postgresOutputLabel(query, expr, modernExtract);
  }
  return labels;
}

// PostgreSQL's SQL92 target lookup accepts duplicate labels only when
// they select the same value. Compare bound slots (including correlation),
// not just the last name part. Do not erase casts or assume algebraic
// equivalence. Keep work bounded for repeated aliases in a wide SELECT.
inline bool postgresSameTarget(const ModelStatement &query, std::size_t first, std::size_t next) {
  const auto &a = query.projections.at(first), &b = query.projections.at(next);
  if (a.compositeFields || b.compositeFields) return false;
  std::vector<std::pair<ExprId, ExprId>> work{{a.expression, b.expression}};
  std::size_t budget = 128;
  while (!work.empty()) {
    const auto [left, right] = work.back();
    work.pop_back();
    if (!budget) return false;
    --budget;
    if (left == right) continue;
    const auto &x = query.expressions.at(left), &y = query.expressions.at(right);
    if (x.kind != y.kind || x.query || y.query || x.localSymbol != y.localSymbol ||
        x.operands.size() != y.operands.size() || x.operands.size() + work.size() > budget) return false;
    if (x.kind == ExprKind::Name && bool(x.binding) != bool(y.binding)) return false;
    if (x.kind == ExprKind::Name && x.binding && y.binding) {
      if (x.binding->scope != y.binding->scope || x.binding->table != y.binding->table ||
          x.binding->column != y.binding->column) return false;
      continue;
    }
    if (x.kind == ExprKind::Name && !x.binding && !y.binding && !x.localSymbol &&
        query.tables.size() == 1 && query.scope.tables.size() == 1 && !x.extraOrEmpty().rowBinding && !y.extraOrEmpty().rowBinding &&
        x.extraOrEmpty().coalescedBindings.empty() && y.extraOrEmpty().coalescedBindings.empty()) {
      // Without a catalog a and t.a can both be unresolved. If t is the
      // only visible input, a successful resolution identifies the same slot.
      const auto &source = query.scope.tables.front().name;
      const auto sameColumn = [&](const auto &bare, const auto &qualified) {
        return bare.size() == 1 && qualified.size() == 2 &&
               qualified.front() == source && bare.front() == qualified.back();
      };
      if (sameColumn(x.name, y.name) || sameColumn(y.name, x.name)) continue;
    }
    if (x.value != y.value || x.name != y.name || x.distinct != y.distinct) return false;
    switch (x.kind) {
    case ExprKind::Name: case ExprKind::Star:
    case ExprKind::Number: case ExprKind::String: case ExprKind::Null: case ExprKind::Boolean:
    case ExprKind::Binary: case ExprKind::Unary: case ExprKind::Collate:
    case ExprKind::IsNull: case ExprKind::TruthTest:
      break;
    case ExprKind::Call:
      if (x.extraOrEmpty().withinGroup || y.extraOrEmpty().withinGroup || x.extraOrEmpty().aggregateInputOrder || y.extraOrEmpty().aggregateInputOrder ||
          x.postgresOrEmpty().json || y.postgresOrEmpty().json || x.extraOrEmpty().window || y.extraOrEmpty().window) return false;
      break;
    case ExprKind::Cast: case ExprKind::TypedLiteral: {
      if (!x.castType || !y.castType) return false;
      const auto &l = *x.castType, &r = *y.castType;
      if (l.structured || r.structured || l.intervalType || r.intervalType ||
          l.name != r.name || l.nameQuoted != r.nameQuoted || l.modifiers != r.modifiers ||
          l.arrayDimensions != r.arrayDimensions || l.arguments.size() != r.arguments.size()) return false;
      for (std::size_t i = 0; i < l.arguments.size(); ++i)
        if (l.arguments[i].kind != r.arguments[i].kind || l.arguments[i].value != r.arguments[i].value) return false;
      break;
    }
    default: return false;
    }
    for (std::size_t i = 0; i < x.operands.size(); ++i)
      work.emplace_back(x.operands[i], y.operands[i]);
  }
  return true;
}

// Script observation runs before type inference. Carry only types fixed by the
// projection itself. In particular a UNION's left arm only determines names.
inline std::shared_ptr<const SqlType> postgresViewFieldType(const ModelStatement &source,
                                                          const ModelExpression &field,
                                                          bool textLiterals) {
  if (source.setOperation) return {};
  const auto *expr = &field;
  while (expr->kind == ExprKind::Collate && expr->operands.size() == 1)
    expr = &source.expressions.at(expr->operands.front());
  std::shared_ptr<const SqlType> type;
  if (expr->kind == ExprKind::Name && expr->binding && expr->extraOrEmpty().coalescedBindings.empty() &&
      expr->binding->scope == source.id && expr->binding->table < source.tables.size()) {
    const auto &shape = source.tables[expr->binding->table].definition;
    if (shape && expr->binding->column < shape->columns.size())
      type = shape->columns[expr->binding->column].sqlType;
  } else if (expr->castType && (expr->kind == ExprKind::Cast || expr->kind == ExprKind::TypedLiteral)) {
    auto cast = resolveDeclaredType(*expr->castType, DialectProfile{Dialect::PostgreSQL}, TypeUse::Cast);
    if (cast.error.empty()) type = std::make_shared<const SqlType>(std::move(cast.type));
  } else {
    const auto literal = [&]() -> std::string {
      if (expr->kind == ExprKind::Boolean) return "boolean";
      if ((textLiterals || field.kind == ExprKind::Collate) &&
          (expr->kind == ExprKind::String || expr->kind == ExprKind::Null)) return "text";
      if (expr->kind != ExprKind::Number || expr->value.empty()) return {};
      auto digits = std::string_view(expr->value);
      if (digits.find_first_not_of("0123456789") != digits.npos) return {};
      digits.remove_prefix(std::min(digits.size(), digits.find_first_not_of('0')));
      if (digits.size() < 10 || (digits.size() == 10 && digits <= "2147483647")) return "integer";
      if (digits.size() < 19 || (digits.size() == 19 && digits <= "9223372036854775807")) return "bigint";
      return "numeric";
    }();
    if (!literal.empty())
      if (auto resolved = catalogTypeFromText(Dialect::PostgreSQL, literal))
        type = std::make_shared<const SqlType>(std::move(*resolved));
  }
  if (type && field.kind == ExprKind::Collate) {
    auto annotated = *type;
    annotated.collation = field.name;
    type = std::make_shared<const SqlType>(std::move(annotated));
  }
  return type;
}

inline bool postgresViewTypeConflict(const SqlType &a, const SqlType &b, bool modifiersKnown) {
  // Catalog descriptors can omit modifiers, or expose only a broad category.
  // Neither missing information nor a change of nullability proves a conflict.
  using F = TypeFamily;
  const auto known = [](const SqlType &type) {
    if (!type.opaqueName.empty() || type.structured) return false;
    switch (type.family) {
    case F::Boolean: case F::Integer: case F::Decimal: case F::Floating:
    case F::Character: case F::VarCharacter: case F::VarBinary:
    case F::Date: case F::Time: case F::Timestamp: case F::Interval: return true;
    default: return false;
    }
  };
  if (!known(a) || !known(b)) return false;
  if (a.family != b.family || bool(a.arrayDimensions) != bool(b.arrayDimensions)) return true;
  if (a.family == F::VarCharacter && (a.flavor == "TEXT") != (b.flavor == "TEXT") &&
      a.lengthUnit == LengthUnit::Characters && b.lengthUnit == LengthUnit::Characters) return true;
  if (modifiersKnown) {
    if ((a.family == F::Character || a.family == F::VarCharacter) && a.length != b.length) return true;
    if ((a.family == F::Time || a.family == F::Timestamp || a.family == F::Decimal) &&
        a.precision != b.precision) return true;
  }
  const auto different = [](const auto &x, const auto &y) { return x && y && *x != *y; };
  if ((a.family == F::Integer || a.family == F::Floating) && different(a.bits, b.bits)) return true;
  if (a.family == F::Decimal && (different(a.precision, b.precision) || different(a.scale, b.scale)))
    return true;
  if ((a.family == F::Time || a.family == F::Timestamp) &&
      (different(a.precision, b.precision) ||
       (a.timeZone != TimeZoneKind::Unknown && b.timeZone != TimeZoneKind::Unknown && a.timeZone != b.timeZone)))
    return true;
  return different(a.length, b.length);
}

// PostgreSQL projects the explicit aliases from the implicit CTE, not "*". A
// trailing work column remains available inside the recursion but isn't exposed
// by the view. If it duplicates a requested name the outer reference is ambiguous.
inline std::optional<Diagnostic> projectPostgresRecursiveView(const ModelDdl &view, TableDefinition &shape) {
  const auto &aliases = view.columns;
  const auto origin = *view.postgresRecursiveView;
  if (shape.arityKnown && aliases.size() > shape.columns.size())
    return Diagnostic{DiagnosticCode::InvalidQueryShape, origin, "递归视图声明的列数超过查询输出列数"};
  std::unordered_set<std::string_view> selected;
  for (const auto &alias : aliases)
    if (!selected.insert(alias).second)
      return Diagnostic{DiagnosticCode::DuplicateAlias, origin, "递归视图的列名重复：" + alias};
  if (shape.arityKnown) {
    for (std::size_t i = aliases.size(); i < shape.columns.size(); ++i)
      if (selected.count(shape.columns[i].name))
        return Diagnostic{DiagnosticCode::AmbiguousColumn, origin,
                          "递归视图引用的列名与额外的查询输出列重名：" + shape.columns[i].name};
  } else {
    // An unresolved star hides the inner ordinals, not the outer target list.
    shape.columns.clear();
  }
  shape.columns.resize(aliases.size());
  for (std::size_t i = 0; i < aliases.size(); ++i) shape.columns[i].name = aliases[i];
  shape.complete = shape.arityKnown = true;
  return {};
}

// Only the defining SELECT level matters. Scalar subqueries have their own
// expression arenas, so aggregates in those subqueries don't disqualify a view.
inline bool postgresBlocksViewCheck(const ModelStatement &source) {
  if (source.setOperation || !source.ctes.empty() || source.tables.size() != 1 ||
      source.distinct || !source.distinctOn.empty() || !source.groupBy.empty() || source.groupByAll ||
      !source.groupingSets.empty() || source.having || source.limit || source.offset)
    return true;
  const auto &table = source.tables.front();
  if (table.query || table.postgresFunction != PostgresRowFunction::None ||
      table.postgresTableFunction || table.postgresJsonTable ||
      (table.definition && table.definition->kindKnown && table.definition->kind == ObjectKind::MaterializedView))
    return true;
  for (const auto &value : source.expressions) {
    if (value.kind == ExprKind::Window || value.kind == ExprKind::AggregateFilter) return true;
    if (value.kind != ExprKind::Call || value.name.empty()) continue;
    const auto kind = callKind(value, Dialect::PostgreSQL);
    if (kind == RoutineKind::Aggregate || kind == RoutineKind::TableFunction) return true;
  }
  return false;
}

inline std::optional<Diagnostic> postgresViewColumns(const ModelStatement &view, const ModelStatement &source,
                                                     TableDefinition &shape, const TableDefinition *existing) {
  if (view.ddl->object == ObjectKind::View) {
    shape.postgresViewBlocksCheck = view.ddl->postgresRecursiveView || postgresBlocksViewCheck(source);
    if (shape.postgresViewBlocksCheck &&
        (!view.ddl->viewCheck.empty() || (view.ddl->postgresViewOptions && view.ddl->postgresViewOptions->check)))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, source.origin,
                        "CHECK OPTION 需要可自动更新的单表视图，请检查行源、分组、聚合、窗口或行数限制"};
  }
  const auto &aliases = view.ddl->columns;
  if (existing && existing->kindKnown && existing->kind != ObjectKind::View)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, view.origin, "CREATE OR REPLACE VIEW 的目标不是普通视图"};
  if (shape.arityKnown && aliases.size() > shape.columns.size())
    return Diagnostic{DiagnosticCode::InvalidQueryShape, view.origin, "视图列名数量超过查询输出列数"};
  if (!shape.arityKnown) {
    // Unresolved stars can shift all following ordinals. Only explicit names
    // are stable and no claim about the width can be made.
    shape.columns.clear();
    shape.columns.resize(aliases.size());
    shape.complete = false;
  }
  for (std::size_t i = 0; i < aliases.size(); ++i) shape.columns[i].name = aliases[i];
  const bool exactPositions = !source.setOperation && shape.arityKnown &&
      source.projections.size() == shape.columns.size() &&
      std::none_of(source.projections.begin(), source.projections.end(), [&](const ModelProjection &p) {
        return p.compositeFields || source.expressions.at(p.expression).kind == ExprKind::Star;
      });
  const auto position = [&](std::size_t i) {
    return exactPositions ? source.expressions.at(source.projections[i].expression).origin : view.origin;
  };
  const bool compare = existing && existing->kindKnown && existing->complete && existing->arityKnown;
  if (compare && shape.arityKnown && existing->columns.size() > shape.columns.size())
    return Diagnostic{DiagnosticCode::InvalidQueryShape, view.origin,
                      "CREATE OR REPLACE VIEW 不能移除已有列，只能在末尾追加列"};
  std::unordered_set<std::string_view> names;
  for (std::size_t i = 0; i < shape.columns.size(); ++i) {
    auto &column = shape.columns[i];
    // SELECT t.* may have copied all the physical attributes of a column.
    // A view does not inherit its base table's constraints or generation rule.
    column.nonNullKnown = false;
    column.postgresGenerated = PostgresGeneratedStorage::Unknown;
    if (column.sqlType && column.sqlType->nullability != Nullability::Unknown) {
      auto projected = *column.sqlType;
      projected.nullability = Nullability::Unknown;
      column.sqlType = std::make_shared<const SqlType>(std::move(projected));
    }
    if (exactPositions && column.sqlType) {
      const auto &field = source.expressions.at(source.projections[i].expression);
      if (field.kind == ExprKind::Cast || field.kind == ExprKind::TypedLiteral)
        column.postgresModifiersKnown = true;
      else if (field.kind == ExprKind::Name && field.binding && field.binding->scope == source.id &&
               field.binding->table < source.tables.size()) {
        const auto &relation = source.tables[field.binding->table].definition;
        if (relation && field.binding->column < relation->columns.size())
          column.postgresModifiersKnown = relation->columns[field.binding->column].postgresModifiersKnown;
      }
    }
    if (!column.name.empty() && !names.insert(column.name).second)
      return Diagnostic{DiagnosticCode::DuplicateAlias, position(i), "视图输出列名重复：" + column.name};
    if (!compare || i >= existing->columns.size()) continue;
    const auto &old = existing->columns[i];
    if (!column.name.empty() && !old.name.empty() && old.name != column.name)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, position(i),
                        "CREATE OR REPLACE VIEW 不能改变已有列的名称或顺序：" + old.name +
                        "。重命名请使用 ALTER VIEW … RENAME COLUMN"};
    if (!old.sqlType || !column.sqlType) continue;
    if (postgresViewTypeConflict(*old.sqlType, *column.sqlType,
                                 old.postgresModifiersKnown && column.postgresModifiersKnown))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, position(i),
                        "CREATE OR REPLACE VIEW 不能改变已有列的类型或精度：" + old.name};
    const auto &a = old.sqlType->collation;
    const auto &b = column.sqlType->collation;
    if (!a.empty() && !b.empty() && (a.back() != b.back() || (a.size() == b.size() && a != b)))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, position(i),
                        "CREATE OR REPLACE VIEW 不能改变已有列的排序规则：" + old.name};
  }
  if (shape.arityKnown && !aliases.empty() &&
      std::all_of(shape.columns.begin(), shape.columns.end(), [](const auto &column) { return !column.name.empty(); }))
    shape.complete = true;
  return {};
}

} // namespace quesail::sql::compiler
