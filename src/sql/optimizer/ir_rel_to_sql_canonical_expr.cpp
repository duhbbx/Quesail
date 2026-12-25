#include "ir_rel_to_sql_canonical.hpp"
#include "optimizer_internal.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "quesail/sql/optimizer/rex_semantic.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <stdexcept>

namespace quesail::sql::optimizer::ir_canonical_detail {
using namespace compiler;

namespace {

std::string_view canonicalPostgresGroupingType(const SqlType &type) {
  if (const auto bits = signedIntegerBits(type))
    return *bits == 16 ? "smallint" : *bits == 32 ? "integer" : "bigint";
  if (type.family == TypeFamily::Boolean && !type.arrayDimensions &&
      !type.sqliteAffinity && type.opaqueName.empty() && type.flavor.empty())
    return "boolean";
  return {};
}

bool validPageBound(double value) {
  return std::isfinite(value) && value >= 0 && value <= 9007199254740991. &&
         std::floor(value) == value;
}

} // namespace

[[noreturn]] void CanonicalRelSqlRenderer::fail(SourceRange origin, std::string message,
                                                DiagnosticCode code) const {
  throw RenderFailure{{code, origin, std::move(message)}};
}

void CanonicalRelSqlRenderer::visit(SourceRange origin) {
  if (++visits > options.maxVisits)
    fail(origin, "relational SQL visit limit exceeded", DiagnosticCode::ResourceLimit);
  if (options.shouldStop && options.shouldStop())
    fail(origin, "relational SQL generation cancelled", DiagnosticCode::Stopped);
}

void CanonicalRelSqlRenderer::write(std::string_view text) {
  if (text.size() > options.maxBytes - sql.size() - pendingBytes)
    fail({}, "relational SQL byte limit exceeded", DiagnosticCode::ResourceLimit);
  sql.append(text);
}

void CanonicalRelSqlRenderer::appendSuffix(const std::string &suffix) {
  pendingBytes -= suffix.size();
  write(suffix);
}

void CanonicalRelSqlRenderer::identifier(std::string_view text) {
  if (text.empty() || text.find('\0') != std::string_view::npos)
    fail({}, "invalid relational SQL identifier", DiagnosticCode::InvalidQueryShape);
  write(policy.quoteIdentifier(text));
}

void CanonicalRelSqlRenderer::tableAliasSpace() {
  write(policy.supportsAsOnDerivedTable ? " AS " : " ");
}

std::string CanonicalRelSqlRenderer::slotName(std::size_t ordinal) {
  return "c" + std::to_string(ordinal + 1);
}

void CanonicalRelSqlRenderer::column(Input &input, std::size_t i) {
  input.columns.at(i) = true;
  identifier(input.alias);
  write(".");
  identifier(slotName(i));
}

const RelNode &CanonicalRelSqlRenderer::node(RelId id) {
  if (!id || id >= plan.nodes.size())
    fail({}, "invalid relational SQL input ID", DiagnosticCode::InvalidQueryShape);
  return plan.nodes[id];
}

CanonicalRelSqlRenderer::Input CanonicalRelSqlRenderer::input(RelId id) {
  const auto &child = node(id);
  return {&child, "r" + std::to_string(++nextAlias), Demand(child.outputs.size())};
}

const RelNode &CanonicalRelSqlRenderer::unary(const RelNode &n) {
  if (n.inputs.size() != 1)
    fail(n.origin, "relational SQL operator requires exactly one row input");
  return node(n.inputs.front());
}

const RelNode &CanonicalRelSqlRenderer::primary(const RelNode &n) {
  if (n.kind != RelKind::Filter && n.kind != RelKind::Project) return unary(n);
  if (n.inputs.empty())
    fail(n.origin, "relational SQL operator is missing its row input");
  for (std::size_t i = 1; i < n.inputs.size(); ++i) {
    const auto &dependency = node(n.inputs[i]);
    if (dependency.kind != RelKind::Subquery || !dependency.scalar || dependency.query != n.query)
      fail(n.origin, "relational SQL operator has an unsupported dependent input");
  }
  return node(n.inputs.front());
}

bool CanonicalRelSqlRenderer::sameColumn(const ColumnRef &a, const ColumnRef &b) {
  return a.query == b.query && a.table == b.table && a.name == b.name;
}

void CanonicalRelSqlRenderer::sameShape(const RelNode &n, const RelNode &child) {
  if (n.outputs.size() != child.outputs.size() ||
      !std::equal(n.outputs.begin(), n.outputs.end(), child.outputs.begin(), sameColumn))
    fail(n.origin, "relational SQL input and output identities do not agree",
         DiagnosticCode::InvalidQueryShape);
}

void CanonicalRelSqlRenderer::label(const RelNode &n, std::size_t i, bool visible) {
  const auto &output = n.outputs[i];
  if (visible && output.table == std::size_t(-1) && output.name == "expression") {
    const auto &owner = modelQuery(plan, output.query);
    if (i >= owner.projections.size() || owner.projections[i].alias != "expression")
      fail(n.origin, "computed relational outputs require explicit aliases");
  }
  write(" AS ");
  identifier(visible ? output.name : slotName(i));
}

void CanonicalRelSqlRenderer::inputColumns(const RelNode &n, Input &source,
                                           const Demand &needed, bool visible) {
  sameShape(n, *source.node);
  fields(n, needed, visible, [&](auto i) { column(source, i); });
}

void CanonicalRelSqlRenderer::from(RelId id, const Input &source, std::size_t depth) {
  write("(");
  rows(id, source.columns, false, depth + 1);
  write(")");
  tableAliasSpace();
  identifier(source.alias);
}

const ModelExpression &CanonicalRelSqlRenderer::exprAt(QueryId qid, ExprId eid) const {
  const auto &q = modelQuery(plan, qid);
  if (!eid || eid >= q.expressions.size())
    throw std::out_of_range("invalid optimizer expression reference");
  return q.expressions[eid];
}

const ModelExpression *CanonicalRelSqlRenderer::tryExprAt(RexId id) const {
  if (!id) return nullptr;
  const auto [qid, eid] = rexProvenance(plan, id);
  if (!qid || qid > plan.program.queries.size()) return nullptr;
  const auto &q = plan.program.queries[qid - 1];
  if (!eid || eid >= q.expressions.size()) return nullptr;
  return &q.expressions[eid];
}

const ModelExpression &CanonicalRelSqlRenderer::modelExprAt(RexId id) const {
  const auto [qid, eid] = rexProvenance(plan, id);
  return exprAt(qid, eid);
}

std::optional<ColumnRef> CanonicalRelSqlRenderer::scopedModelCol(QueryId qid, ExprId eid,
                                                                 QueryId scope,
                                                                 bool allowArray) const {
  const auto &e = exprAt(qid, eid);
  const auto &t = plan.program.types.get(e.sqlType);
  if (e.kind != ModelExprKind::Name || e.localSymbol || e.outputColumn || !e.binding ||
      !e.extraOrEmpty().coalescedBindings.empty() || e.binding->scope != scope ||
      (!allowArray && (t.family == TypeFamily::Unknown || t.family == TypeFamily::Null ||
                       t.arrayDimensions || t.sqliteAffinity || !t.opaqueName.empty())))
    return {};
  const auto &q = modelQuery(plan, scope);
  if (e.binding->table >= q.tables.size()) return {};
  const auto &def = q.tables[e.binding->table].definition;
  if (!def || e.binding->column >= def->columns.size()) return {};
  return ColumnRef{scope, e.binding->table, def->columns[e.binding->column].name};
}

void CanonicalRelSqlRenderer::expression(QueryId qid, ExprId eid,
                                         std::initializer_list<Input *> scope,
                                         ExpressionScope mode) {
  const bool positional = mode == ExpressionScope::Sort;
  const bool grouped = mode == ExpressionScope::Grouped || mode == ExpressionScope::GroupedWindow;
  const bool windowed = mode == ExpressionScope::Windowed || mode == ExpressionScope::GroupedWindow;
  const auto subqueryScope = [&](QueryId owner, QueryId child, const ScalarDependency &dependency) {
    return !dependency.correlated ||
           (!grouped && scope.size() && modelQuery(plan, child).scope.parent == owner);
  };
  std::vector<ExprId> pending{eid};
  while (!pending.empty()) {
    const ExprId partId = pending.back();
    pending.pop_back();
    const auto &e = exprAt(qid, partId);
    visit(e.origin);
    if (e.localSymbol || (e.extraOrEmpty().window && (!windowed || e.kind != ModelExprKind::Window)) ||
        (e.distinct && e.kind != ModelExprKind::Call))
      fail(e.origin, "relational SQL expression contains procedural or window state");
    if (!e.query && (e.kind == ModelExprKind::Subquery || e.kind == ModelExprKind::Exists ||
                     (e.kind == ModelExprKind::Quantified && e.operands.size() != 2)))
      fail(e.origin, "relational SQL expression is missing a nested query");
    if (e.query) {
      const auto dependency = scalarInputs.find({qid, e.query});
      if (dependency == scalarInputs.end() || !subqueryScope(qid, e.query, dependency->second))
        fail(e.origin, "relational SQL expression requires a subquery in its declared scope");
      if (e.kind != ModelExprKind::Exists && node(dependency->second.root).outputs.size() != 1)
        fail(e.origin, "relational SQL expression subquery must return one column");
    }
    if (positional && e.outputColumn) continue;
    switch (e.kind) {
    case ModelExprKind::Name:
    case ModelExprKind::Number:
    case ModelExprKind::Boolean:
    case ModelExprKind::Null:
    case ModelExprKind::String:
    case ModelExprKind::Binary:
    case ModelExprKind::Unary:
    case ModelExprKind::Cast:
    case ModelExprKind::IsNull:
    case ModelExprKind::TruthTest:
    case ModelExprKind::Between:
    case ModelExprKind::In:
    case ModelExprKind::Exists:
    case ModelExprKind::Subquery:
    case ModelExprKind::Quantified:
    case ModelExprKind::Case:
    case ModelExprKind::ArrayConstructor:
    case ModelExprKind::Subscript:
      break;
    case ModelExprKind::Row:
      if (!grouped || e.value != "ROW" || e.operands.empty() || e.operands.size() > 8 ||
          !std::all_of(e.operands.begin(), e.operands.end(), [&](auto child) {
            return signedIntegerBits(plan.program.types.get(exprAt(qid, child).sqlType)).has_value();
          }))
        fail(e.origin, "relational SQL supports typed integer ROW keys in grouped expressions");
      break;
    case ModelExprKind::Window:
      if (!windowed || !e.extraOrEmpty().window || e.operands.empty())
        fail(e.origin, "relational SQL window expression needs a window projection");
      break;
    case ModelExprKind::Call: {
      if (!grouped && !windowed)
        fail(e.origin, "relational SQL aggregate or window call requires its owning operator");
      if (grouped && !e.distinct && e.operands.size() == 2 && e.name.size() == 2 &&
          e.name[0] == "pg_catalog" && e.name[1] == "numeric_div")
        break;
      const bool pgNative = nativePostgres(policy.profile);
      const auto routine = builtinOperator(policy.profile, e.name, e.nameQuoted, e.operands.size());
      if (!routine ||
          (pgNative && e.routineResolved &&
           (e.extraOrEmpty().routineSchema != "pg_catalog" || e.routineKind != routine->kind ||
            e.routineVolatility != FunctionVolatility::Immutable)))
        fail(e.origin, "relational SQL needs a verified aggregate call");
      const auto name = routine->name;
      if (windowed && routine->kind == RoutineKind::Window && !e.distinct) break;
      if (grouped && name == "GROUPING" && !e.distinct && e.name.size() == 1) break;
      if (routine->kind != RoutineKind::Aggregate)
        fail(e.origin, "relational SQL aggregate function is unsupported");
      if (e.operands.size() != 1 ||
          (name != "COUNT" && name != "SUM" && name != "MIN" && name != "MAX" && name != "AVG"))
        fail(e.origin, "relational SQL aggregate function is unsupported");
      const auto &argument = exprAt(qid, e.operands.front());
      if (name == "COUNT" && !e.distinct && argument.kind == ModelExprKind::Star && argument.name.empty())
        continue;
      if (name == "COUNT" && e.distinct && argument.kind == ModelExprKind::Row && argument.value == "ROW")
        break;
      if (pgNative) {
        const auto &type = plan.program.types.get(argument.sqlType);
        const bool nativeDecimal = (name == "SUM" || name == "MIN" || name == "MAX") &&
                                   type.family == TypeFamily::Decimal && !type.arrayDimensions &&
                                   !type.sqliteAffinity && type.opaqueName.empty() &&
                                   type.flavor.empty();
        const bool boundedDecimal =
            (name == "AVG" || name == "COUNT") && boundedPostgresNumeric(type);
        if (!signedIntegerBits(type) && !nativeDecimal && !boundedDecimal)
          fail(argument.origin,
               "relational SQL aggregate argument needs a verified integer or supported exact numeric type");
      }
      break;
    }
    case ModelExprKind::AggregateFilter:
      if ((!grouped && !windowed) || e.operands.size() != 2)
        fail(e.origin, "relational SQL aggregate FILTER requires a grouped or window operator");
      break;
    default:
      fail(e.origin, "relational SQL backend does not yet support this scalar expression");
    }
    if (e.outputColumn || e.operands.size() > options.maxVisits - visits ||
        pending.size() > options.maxVisits - visits - e.operands.size())
      fail(e.origin, "invalid or excessive relational expression inputs",
           DiagnosticCode::ResourceLimit);
    pending.insert(pending.end(), e.operands.begin(), e.operands.end());
  }
  const auto resolve = [&](QueryId query, ExprId id) -> std::optional<std::vector<std::string>> {
    const auto &e = exprAt(query, id);
    if (e.outputColumn) {
      if (positional && scope.size() == 1 && *e.outputColumn < (*scope.begin())->node->outputs.size()) {
        auto &source = **scope.begin();
        source.columns[*e.outputColumn] = true;
        return std::vector<std::string>{source.alias, slotName(*e.outputColumn)};
      }
      return {};
    }
    const auto &type = plan.program.types.get(e.sqlType);
    const auto binding =
        e.binding ? scopedModelCol(query, id, e.binding->scope, type.arrayDimensions != 0)
                  : std::nullopt;
    if (!binding) return {};
    std::optional<std::vector<std::string>> match;
    const auto resolveFrom = [&](Input *source) {
      for (std::size_t i = 0; i < source->node->outputs.size(); ++i) {
        if (sameColumn(*binding, source->node->outputs[i])) {
          if (match) return false;
          source->columns[i] = true;
          match = std::vector<std::string>{source->alias, slotName(i)};
        }
      }
      return true;
    };
    if (binding->query == query) {
      for (auto *source : scope)
        if (!resolveFrom(source)) return {};
    } else {
      for (auto *source : outerInputs)
        if (!resolveFrom(source)) return {};
      if (!match && outerInputs.empty()) {
        for (auto *source : scope)
          if (!resolveFrom(source)) return {};
      }
    }
    return match;
  };
  auto printerOptions = options;
  printerOptions.maxBytes -= sql.size() + pendingBytes;
  printerOptions.compactExpressions = true;
  const auto resolveQuery = [&](QueryId target) -> std::optional<std::string> {
    const auto dependency = scalarInputs.find({qid, target});
    if (dependency == scalarInputs.end() || !subqueryScope(qid, target, dependency->second))
      return {};
    const auto root = dependency->second.root;
    const auto begin = sql.size();
    const auto outer = outerInputs.size();
    if (dependency->second.correlated)
      outerInputs.insert(outerInputs.end(), scope.begin(), scope.end());
    rows(root, Demand(node(root).outputs.size(), true), false, rowDepth + 1);
    outerInputs.resize(outer);
    auto text = sql.substr(begin);
    sql.resize(begin);
    return text;
  };
  auto rendered = generateExpression(plan.program, qid, eid, policy.profile,
                                     std::move(printerOptions), resolve, resolveQuery);
  if (!rendered.ok()) {
    auto diag = std::move(rendered.diagnostics.front());
    diag.range = exprAt(qid, eid).origin;
    throw RenderFailure{std::move(diag)};
  }
  write(rendered.sql);
}

void CanonicalRelSqlRenderer::renderRexExpr(RexId rid, std::initializer_list<Input *> scope,
                                            ExpressionScope mode) {
  auto it = scope.begin();
  Input *first = (scope.size() >= 1) ? *it++ : nullptr;
  Input *second = (scope.size() >= 2) ? *it : nullptr;
  const auto resolveInput = [&](std::size_t ord) -> std::string {
    if (first && ord < first->node->outputs.size()) {
      first->columns.at(ord) = true;
      return policy.quoteIdentifier(first->alias) + "." + policy.quoteIdentifier(slotName(ord));
    }
    if (first && second) {
      const std::size_t rightOrd = ord - first->node->outputs.size();
      if (rightOrd < second->node->outputs.size()) {
        second->columns.at(rightOrd) = true;
        return policy.quoteIdentifier(second->alias) + "." +
               policy.quoteIdentifier(slotName(rightOrd));
      }
    }
    throw std::out_of_range("Rex input ordinal out of scope");
  };
  write(plan.rex.renderSql(rid, policy, resolveInput, [&](const auto &mref) {
    const auto begin = sql.size();
    expression(mref.query, mref.expression, scope, mode);
    auto captured = sql.substr(begin);
    sql.resize(begin);
    return captured;
  }));
}

bool CanonicalRelSqlRenderer::rexMatchesScope(RexId rid, std::initializer_list<Input *> scope,
                                              std::size_t depth) const {
  if (!rid || rid >= plan.rex.nodes.size() || depth > 32) return false;
  const auto &rn = plan.rex.nodes[rid];
  if (rn.kind == RexKind::InputRef) {
    auto it = scope.begin();
    Input *first = scope.size() >= 1 ? *it++ : nullptr;
    Input *second = scope.size() >= 2 ? *it : nullptr;
    const ColumnRef *tgt =
        (first && rn.inputOrdinal < first->node->outputs.size())
            ? &first->node->outputs[rn.inputOrdinal]
            : ((first && second &&
                rn.inputOrdinal - first->node->outputs.size() < second->node->outputs.size())
                   ? &second->node->outputs[rn.inputOrdinal - first->node->outputs.size()]
                   : nullptr);
    return tgt && (!rn.column || rn.column->name.empty() || sameColumn(*tgt, *rn.column));
  }
  return std::all_of(rn.args.begin(), rn.args.end(),
                     [&](RexId a) { return rexMatchesScope(a, scope, depth + 1); });
}

bool CanonicalRelSqlRenderer::hasPredicates(const RelNode &n) {
  return !n.rexPredicates.empty();
}

void CanonicalRelSqlRenderer::emitKey(const RelNode &n, std::size_t i,
                                      std::initializer_list<Input *> scope,
                                      ExpressionScope mode) {
  const RexId rid = n.rexKeys[i];
  const auto [qid, eid] = rexProvenance(plan, rid);
  const bool pgCast = qid && nativePostgres(policy.profile) && exprAt(qid, eid).kind == ModelExprKind::Cast;
  const bool useRex = !qid || (!pgCast && outerInputs.empty() && n.kind != RelKind::Values &&
                               plan.rex.get(rid).kind != RexKind::ModelRef &&
                               rexMatchesScope(rid, scope));
  if (useRex) renderRexExpr(rid, scope, mode);
  else expression(qid, eid, scope, mode);
}

void CanonicalRelSqlRenderer::predicates(const RelNode &n, std::initializer_list<Input *> scope,
                                         ExpressionScope mode) {
  const bool allowRex = scope.size() <= 2 && outerInputs.empty() &&
                        (mode == ExpressionScope::Scalar ||
                         (mode == ExpressionScope::Grouped && !nativePostgres(policy.profile)));
  for (std::size_t i = 0; i < n.rexPredicates.size(); ++i) {
    if (i) write(" AND ");
    write("(");
    const RexId rid = n.rexPredicates[i];
    const auto [qid, eid] = rexProvenance(plan, rid);
    if (!qid || (allowRex && plan.rex.get(rid).kind != RexKind::ModelRef &&
                 rexMatchesScope(rid, scope)))
      renderRexExpr(rid, scope, mode);
    else
      expression(qid, eid, scope, mode);
    write(")");
  }
}

void CanonicalRelSqlRenderer::scalarTypeSql(const SqlType &type, SourceRange origin) {
  if (type.sqliteAffinity || !type.opaqueName.empty())
    fail(origin, "relational SQL VALUES type is outside the PostgreSQL backend");
  if (const auto bits = signedIntegerBits(type)) {
    write(*bits == 16 ? "smallint" : *bits == 32 ? "integer" : "bigint");
    return;
  }
  switch (type.family) {
  case TypeFamily::Boolean:
    write("boolean");
    return;
  case TypeFamily::Decimal:
    if (type.scale && !type.precision) break;
    write("numeric");
    if (type.precision) {
      write("(");
      write(std::to_string(*type.precision));
      if (type.scale) {
        write(",");
        write(std::to_string(*type.scale));
      }
      write(")");
    }
    return;
  case TypeFamily::Floating:
    if (type.bits == 32 || type.bits == 64) {
      write(type.bits == 32 ? "real" : "double precision");
      return;
    }
    break;
  case TypeFamily::Date:
    write("date");
    return;
  default:
    break;
  }
  fail(origin, "relational SQL VALUES needs a renderable PostgreSQL output type");
}

void CanonicalRelSqlRenderer::typeSql(TypeId id, SourceRange origin) {
  const auto &type = plan.program.types.get(id);
  if (!type.arrayDimensions) {
    scalarTypeSql(type, origin);
    return;
  }
  auto element = type;
  element.arrayDimensions = 0;
  scalarTypeSql(element, origin);
  write("[]");
}

void CanonicalRelSqlRenderer::unpivotText(std::string_view value, SourceRange origin) {
  if (value.find('\0') != std::string_view::npos)
    fail(origin, "PostgreSQL UNPIVOT labels cannot contain NUL", DiagnosticCode::InvalidQueryShape);
  write("E'");
  for (char ch : value) {
    if (ch == '\\' || ch == '\'') write(std::string_view(&ch, 1));
    write(std::string_view(&ch, 1));
  }
  write("'::pg_catalog.text");
}

void CanonicalRelSqlRenderer::groupKeys(const std::vector<RexId> &rexKeys, Input &source) {
  for (std::size_t i = 0; i < rexKeys.size(); ++i) {
    const RexId rid = rexKeys[i];
    const auto [qid, rawEid] = rexProvenance(plan, rid);
    if (qid) {
      auto eid = rawEid;
      const auto &original = exprAt(qid, eid);
      if (original.outputColumn) {
        const auto &owner = modelQuery(plan, qid);
        if (*original.outputColumn >= owner.projections.size())
          fail(original.origin, "relational SQL group ordinal is outside the projection",
               DiagnosticCode::InvalidQueryShape);
        eid = owner.projections[*original.outputColumn].expression;
      }
      const auto &key = exprAt(qid, eid);
      if (!scopedModelCol(qid, eid, qid, false) ||
          canonicalPostgresGroupingType(plan.program.types.get(key.sqlType)).empty())
        fail(key.origin,
             "relational SQL grouping needs a bound PostgreSQL integer or Boolean column");
      if (i) write(", ");
      expression(qid, eid, {&source});
    } else {
      if (i) write(", ");
      renderRexExpr(rid, {&source}, ExpressionScope::Scalar);
    }
  }
}

void CanonicalRelSqlRenderer::groupBy(const RelNode &group, Input &source) {
  write(" GROUP BY ");
  if (!group.rexGroupingSets.empty()) {
    write("GROUPING SETS (");
    for (std::size_t i = 0; i < group.rexGroupingSets.size(); ++i) {
      visit(group.origin);
      if (i) write(", ");
      write("(");
      groupKeys(group.rexGroupingSets[i], source);
      write(")");
    }
    write(")");
  } else if (group.rexKeys.empty()) {
    write("()");
  } else {
    groupKeys(group.rexKeys, source);
  }
}

void CanonicalRelSqlRenderer::order(const RelNode &n, Input &source) {
  const std::size_t keyCount = n.rexKeys.size();
  if (!keyCount || keyCount != n.descending.size() || keyCount != n.nullOrdering.size())
    fail(n.origin, "relational SQL ordering metadata is incomplete",
         DiagnosticCode::InvalidQueryShape);
  write(" ORDER BY ");
  const auto emitSortKey = [&](std::size_t idx) {
    emitKey(n, idx, {&source}, ExpressionScope::Sort);
  };
  for (std::size_t i = 0; i < keyCount; ++i) {
    if (i) write(", ");
    if (!policy.supportsNullsOrdering &&
        (n.nullOrdering[i] == "FIRST" || n.nullOrdering[i] == "LAST")) {
      write("CASE WHEN ");
      emitSortKey(i);
      write(n.nullOrdering[i] == "FIRST" ? " IS NULL THEN 0 ELSE 1 END, "
                                         : " IS NULL THEN 1 ELSE 0 END, ");
    }
    emitSortKey(i);
    write(n.descending[i] ? " DESC" : " ASC");
    if (policy.supportsNullsOrdering) {
      if (n.nullOrdering[i] == "FIRST") write(" NULLS FIRST");
      else if (n.nullOrdering[i] == "LAST") write(" NULLS LAST");
      else if (!n.nullOrdering[i].empty())
        fail(n.origin, "invalid relational SQL NULL ordering", DiagnosticCode::InvalidQueryShape);
    } else if (!n.nullOrdering[i].empty() && n.nullOrdering[i] != "FIRST" &&
               n.nullOrdering[i] != "LAST") {
      fail(n.origin, "invalid relational SQL NULL ordering", DiagnosticCode::InvalidQueryShape);
    }
  }
}

void CanonicalRelSqlRenderer::page(const RelNode &n, const RelNode *ordering) {
  if (n.withTies || !n.rowOffset || !validPageBound(*n.rowOffset) ||
      (!n.rowLimit && !n.rexKeys.empty()) || (n.rowLimit && !validPageBound(*n.rowLimit)))
    fail(n.origin, "relational SQL pagination requires literal LIMIT and OFFSET without ties");
  const auto uStr = [](double v) { return std::to_string(static_cast<std::uint64_t>(v)); };
  switch (policy.pagination) {
  case PlanPaginationStyle::LimitOffset:
    if (n.rowLimit) write(" LIMIT " + uStr(*n.rowLimit));
    if (*n.rowOffset) write(" OFFSET " + uStr(*n.rowOffset));
    break;
  case PlanPaginationStyle::LimitMaxOffset:
  case PlanPaginationStyle::LimitNegOneOffset:
    if (n.rowLimit) {
      write(" LIMIT " + uStr(*n.rowLimit));
      if (*n.rowOffset) write(" OFFSET " + uStr(*n.rowOffset));
    } else if (*n.rowOffset) {
      write(policy.pagination == PlanPaginationStyle::LimitMaxOffset
                ? " LIMIT 18446744073709551615 OFFSET "
                : " LIMIT -1 OFFSET ");
      write(uStr(*n.rowOffset));
    }
    break;
  case PlanPaginationStyle::OffsetFetch:
    if (*n.rowOffset) write(" OFFSET " + uStr(*n.rowOffset) + " ROWS");
    if (n.rowLimit) write(" FETCH NEXT " + uStr(*n.rowLimit) + " ROWS ONLY");
    break;
  case PlanPaginationStyle::TopOrOffsetFetch:
    if (!ordering && *n.rowOffset == 0) break;
    if (!ordering) write(" ORDER BY (SELECT NULL)");
    write(" OFFSET ");
    write(uStr(*n.rowOffset));
    write(" ROWS");
    if (n.rowLimit) {
      write(" FETCH NEXT ");
      write(uStr(*n.rowLimit));
      write(" ROWS ONLY");
    }
    break;
  }
}

std::optional<int> CanonicalRelSqlRenderer::integerWidth(RelId id, std::size_t col,
                                                         std::size_t depth) {
  const auto &n = node(id);
  visit(n.origin);
  if (depth >= options.maxNesting || depth >= 128 || col >= n.outputs.size()) return {};
  const auto &q = modelQuery(plan, n.query);
  if (n.kind == RelKind::Values && n.valueTypes.size() == n.outputs.size())
    return signedIntegerBits(plan.program.types.get(n.valueTypes[col]));
  if ((n.kind == RelKind::Project || n.kind == RelKind::Calc) &&
      n.rexKeys.size() == n.outputs.size()) {
    const RexId rid = n.rexKeys[col];
    const auto [qid, eid] = rexProvenance(plan, rid);
    if (!qid) {
      const auto &rn = plan.rex.get(rid);
      if (rn.kind == RexKind::Null || rn.kind == RexKind::String ||
          rn.kind == RexKind::Parameter)
        return {};
      return rn.sqlType ? signedIntegerBits(plan.program.types.get(rn.sqlType)) : std::nullopt;
    }
    const auto &e = exprAt(qid, eid);
    if (e.kind == ModelExprKind::Null || e.kind == ModelExprKind::String ||
        e.kind == ModelExprKind::Parameter || e.kind == ModelExprKind::Star)
      return {};
    return signedIntegerBits(plan.program.types.get(e.sqlType));
  }
  if (n.kind == RelKind::Scan && n.table && *n.table < q.tables.size()) {
    const auto &table = sourceDefinition(q.tables[*n.table]);
    if (!table || col >= table->columns.size() || !table->columns[col].sqlType) return {};
    return signedIntegerBits(*table->columns[col].sqlType);
  }
  if (n.kind == RelKind::WorkingTableScan && n.workingSeed)
    return integerWidth(n.workingSeed, col, depth + 1);
  if ((n.kind == RelKind::Join || n.kind == RelKind::Correlate) && !n.distinct &&
      n.inputs.size() == 2) {
    const auto &left = node(n.inputs[0]);
    const auto &right = node(n.inputs[1]);
    if (n.outputs.size() != left.outputs.size() + right.outputs.size()) return {};
    const auto side = col < left.outputs.size() ? 0u : 1u;
    const auto ordinal = side ? col - left.outputs.size() : col;
    const auto &child = side ? right : left;
    if (!sameColumn(n.outputs[col], child.outputs[ordinal])) return {};
    return integerWidth(n.inputs[side], ordinal, depth + 1);
  }
  if (n.kind == RelKind::Values && n.valueCount && n.outputs.size() <= options.maxVisits / n.valueCount &&
      n.rexKeys.size() == n.valueCount * n.outputs.size()) {
    std::optional<int> width;
    for (std::size_t i = 0; i < n.valueCount; ++i) {
      const auto &value = modelExprAt(n.rexKeys[i * n.outputs.size() + col]);
      visit(value.origin);
      if (value.kind == ModelExprKind::Null) continue;
      const auto type = signedIntegerBits(plan.program.types.get(value.sqlType));
      if (!type || value.kind == ModelExprKind::String || value.kind == ModelExprKind::Parameter) return {};
      width = std::max(width.value_or(0), *type);
    }
    return width;
  }
  if (n.kind == RelKind::Coerce && n.inputs.size() == 1) {
    const auto found = std::find_if(n.integerWidenings.begin(), n.integerWidenings.end(),
                                    [&](const auto &coercion) { return coercion.ordinal == col; });
    if (found != n.integerWidenings.end())
      return signedIntegerBits(plan.program.types.get(found->target));
    return integerWidth(n.inputs.front(), col, depth + 1);
  }
  if ((n.kind == RelKind::SemiJoin || n.kind == RelKind::AntiJoin || n.kind == RelKind::MarkJoin) &&
      !n.inputs.empty() && col < node(n.inputs.front()).outputs.size())
    return integerWidth(n.inputs.front(), col, depth + 1);
  if (n.inputs.size() == 1 &&
      (n.kind == RelKind::Sort || n.kind == RelKind::Limit || n.kind == RelKind::Filter ||
       n.kind == RelKind::Rename || n.kind == RelKind::Subquery || n.kind == RelKind::Sample ||
       (n.kind == RelKind::Calc && n.rexKeys.empty()) ||
       (n.kind == RelKind::Aggregate && n.distinct)))
    return integerWidth(n.inputs.front(), col, depth + 1);
  if (n.kind == RelKind::SetOperation && n.inputs.size() >= 2) {
    int width = 0;
    for (const auto arm : n.inputs) {
      const auto bit = integerWidth(arm, col, depth + 1);
      if (!bit) return {};
      width = std::max(width, *bit);
    }
    return width;
  }
  return {};
}

bool CanonicalRelSqlRenderer::exactNumericUnionState(RelId id, std::size_t ordinal) {
  const auto &src = node(id);
  if ((src.kind != RelKind::Project && src.kind != RelKind::Calc) ||
      src.rexKeys.size() != src.outputs.size() || ordinal >= src.rexKeys.size())
    return false;
  const auto [qid, eid] = rexProvenance(plan, src.rexKeys[ordinal]);
  if (!qid || !eid) return false;
  const auto &expr = exprAt(qid, eid);
  const auto &call = expr.kind == ModelExprKind::AggregateFilter && expr.operands.size() == 2
                         ? exprAt(qid, expr.operands.front())
                         : expr;
  if (call.kind != ModelExprKind::Call || call.operands.size() != 1 || call.distinct ||
      call.extraOrEmpty().window)
    return false;
  const auto native = builtinOperator(plan.program.sourceDialect, call.name, call.nameQuoted, 1);
  const auto &value = exprAt(qid, call.operands.front());
  const auto &type = plan.program.types.get(value.sqlType);
  if (!native) return false;
  const auto name = native->name;
  const bool acceptedInput =
      name == "SUM" ? signedIntegerBits(type) == 64 || boundedPostgresNumeric(type).has_value()
                    : (name == "MIN" || name == "MAX") && boundedPostgresNumeric(type).has_value();
  return acceptedInput && plan.program.types.get(call.sqlType) ==
                              resolveAggregateType(plan.program.sourceDialect, name, type).type;
}

const SqlType *CanonicalRelSqlRenderer::directUnionFieldType(RelId id, std::size_t ordinal,
                                                             std::size_t depth) {
  const auto &src = node(id);
  if (depth >= std::min<std::size_t>(64, options.maxNesting) || ordinal >= src.outputs.size())
    return nullptr;
  visit(src.origin);
  if ((src.kind == RelKind::Project || src.kind == RelKind::Calc) &&
      src.rexKeys.size() == src.outputs.size()) {
    const auto [qid, eid] = rexProvenance(plan, src.rexKeys[ordinal]);
    return qid && qid == src.query && scopedModelCol(qid, eid, qid, false)
               ? &plan.program.types.get(exprAt(qid, eid).sqlType)
               : nullptr;
  }
  if (src.kind == RelKind::Scan && src.table) {
    const auto &query = modelQuery(plan, src.query);
    const auto &field = src.outputs[ordinal];
    if (!query.catalogChecked || field.query != query.id || field.table != src.table ||
        *src.table >= query.tables.size())
      return nullptr;
    const auto &table = query.tables[*src.table].definition;
    if (!table || !table->complete) return nullptr;
    const auto col = std::find_if(table->columns.begin(), table->columns.end(),
                                  [&](const auto &candidate) { return candidate.name == field.name; });
    return col == table->columns.end() ? nullptr : col->sqlType.get();
  }
  if (src.inputs.size() != 1 || node(src.inputs.front()).outputs.size() != src.outputs.size())
    return nullptr;
  switch (src.kind) {
  case RelKind::Coerce:
    if (std::any_of(src.integerWidenings.begin(), src.integerWidenings.end(),
                    [&](const auto &cast) { return cast.ordinal == ordinal; }))
      return nullptr;
    break;
  case RelKind::Filter:
  case RelKind::Rename:
  case RelKind::Sort:
  case RelKind::Limit:
  case RelKind::Subquery:
    break;
  default:
    return nullptr;
  }
  return directUnionFieldType(src.inputs.front(), ordinal, depth + 1);
}

bool CanonicalRelSqlRenderer::isNullAwareAntiJoin(const RelNode &join) const {
  if (join.kind != RelKind::AntiJoin || join.rexPredicates.size() != 1) return false;
  const auto *test = tryExprAt(join.rexPredicates.front());
  if (!test) return false;
  return (test->kind == ModelExprKind::In && test->value == "NOT IN") ||
         (test->kind == ModelExprKind::Quantified &&
          (test->value == "<> ALL" || test->value == "!= ALL"));
}

std::optional<std::pair<ColumnRef, ColumnRef>> CanonicalRelSqlRenderer::boundJoinKeys(
    const RelNode &join, const JoinKeyPair &keys) const {
  if (join.inputs.size() != 2 || join.rexPredicates.size() != 1) return {};
  const auto &outer = plan.nodes.at(join.inputs[0]);
  const auto &inner = plan.nodes.at(join.inputs[1]);
  const auto lq = rexProvenance(plan, keys.left).first;
  const auto rq = rexProvenance(plan, keys.right).first;
  if (!lq || !rq) return {};
  const auto *left = tryExprAt(keys.left);
  const auto *right = tryExprAt(keys.right);
  if (!left || !right || !left->binding || !right->binding ||
      (left->binding->scope == right->binding->scope &&
       left->binding->table == right->binding->table))
    return {};
  auto a = scopedScalarColumn(plan, keys.left, left->binding->scope);
  auto b = scopedScalarColumn(plan, keys.right, right->binding->scope);
  const auto contains = [](const RelNode &src, const ColumnRef &key) {
    return std::count_if(src.outputs.begin(), src.outputs.end(), [&](const auto &field) {
             return key.query == field.query && key.table == field.table && key.name == field.name;
           }) == 1;
  };
  if (!a || !b || !contains(outer, *a) || !contains(inner, *b)) return {};
  return std::make_pair(std::move(*a), std::move(*b));
}

std::optional<std::pair<ColumnRef, ColumnRef>>
CanonicalRelSqlRenderer::resolveMembershipColumns(const RelNode &join) const {
  if (!join.membershipKeys || join.rexPredicates.size() != 1) return {};
  const auto &keys = *join.membershipKeys;
  const auto *lp = tryExprAt(keys.left);
  const auto *rp = tryExprAt(keys.right);
  if (!lp || !rp) return {};
  const auto &left = plan.program.types.get(lp->sqlType);
  const auto &right = plan.program.types.get(rp->sqlType);
  if (optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql) {
    const auto pqid = rexProvenance(plan, join.rexPredicates.front()).first;
    if (!postgresOperatorsUnshadowed(plan, pqid ? pqid : join.query)) return {};
    const bool integer = signedIntegerBits(left) && signedIntegerBits(right);
    const bool boolean = canonicalPostgresGroupingType(left) == "boolean" &&
                         canonicalPostgresGroupingType(right) == "boolean";
    if (!integer && !boolean) return {};
  } else if (!signedIntegerBits(left) || !sameIntegerType(plan, keys.left, keys.right)) {
    return {};
  }
  return boundJoinKeys(join, keys);
}

std::optional<std::pair<ColumnRef, ColumnRef>>
CanonicalRelSqlRenderer::resolveCorrelationColumns(const RelNode &join) const {
  if (!join.correlationKeys) return {};
  const auto &keys = *join.correlationKeys;
  const auto *lp = tryExprAt(keys.left);
  if (!lp || !sameIntegerType(plan, keys.left, keys.right) ||
      !signedIntegerBits(plan.program.types.get(lp->sqlType)))
    return {};
  return boundJoinKeys(join, keys);
}

void CanonicalRelSqlRenderer::integerArrayArgument(RexId ref, Input &source) {
  const auto [qid, eid] = rexProvenance(plan, ref);
  if (!qid || !eid) fail({}, "native array expansion needs a model-backed array argument");
  const auto &argument = exprAt(qid, eid);
  auto element = plan.program.types.get(argument.sqlType);
  if (element.arrayDimensions < 1)
    fail(argument.origin, "native array expansion needs a typed array");
  element.arrayDimensions = 0;
  if (!signedIntegerBits(element))
    fail(argument.origin, "native array expansion requires exact integer elements");
  if (argument.kind == ModelExprKind::Name && argument.binding && !argument.outputColumn &&
      !argument.localSymbol && argument.extraOrEmpty().coalescedBindings.empty()) {
    const auto &binding = *argument.binding;
    const auto &scope = modelQuery(plan, binding.scope);
    const auto &definition = scope.tables.at(binding.table).definition;
    if (!definition || binding.column >= definition->columns.size())
      fail(argument.origin, "array expansion has an incomplete column binding");
    const ColumnRef field{binding.scope, binding.table, definition->columns[binding.column].name};
    const auto emit = [&](Input &src) {
      const auto &outputs = src.node->outputs;
      const auto found = std::find_if(outputs.begin(), outputs.end(), [&](const auto &candidate) {
        return sameColumn(candidate, field);
      });
      if (found == outputs.end()) return false;
      column(src, static_cast<std::size_t>(found - outputs.begin()));
      return true;
    };
    if (!emit(source) && std::none_of(outerInputs.rbegin(), outerInputs.rend(),
                                      [&](auto *src) { return emit(*src); }))
      fail(argument.origin, "array expansion is missing its input binding");
  } else if (argument.kind == ModelExprKind::ArrayConstructor) {
    expression(qid, eid, {&source});
  } else if (argument.kind == ModelExprKind::Cast && argument.operands.size() == 1) {
    const auto &value = exprAt(qid, argument.operands.front());
    if (value.kind != ModelExprKind::Null && value.kind != ModelExprKind::String &&
        value.kind != ModelExprKind::ArrayConstructor)
      fail(argument.origin,
           "native array expansion requires an integer array constructor or literal cast");
    expression(qid, eid, {&source});
  } else {
    fail(argument.origin, "native array expansion requires a bound integer array");
  }
}

} // namespace quesail::sql::optimizer::ir_canonical_detail
