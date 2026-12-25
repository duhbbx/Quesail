#include "hep_internal.hpp"
#include "quesail/sql/optimizer/rex_semantic.hpp"
#include <cctype>

namespace quesail::sql::optimizer::detail {
namespace {

using namespace compiler;

std::string upperAscii(std::string s) {
  for (char &ch : s)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return s;
}

bool hasSingleOutput(const RelNode &node, const ColumnRef &col) {
  return std::count_if(node.outputs.begin(), node.outputs.end(),
                       [&](const ColumnRef &out) { return same(out, col); }) == 1;
}

bool isPureInnerExpression(LogicalPlan &plan, RexId ref, QueryId innerQueryId,
                           const RelNode &innerSource, std::size_t depth = 0) {
  if (depth > 32)
    return false;
  const auto fl = rexExprFlags(plan, ref);
  const auto kind = rexExprKind(plan, ref);
  if (fl.localSymbol || kind == ModelExprKind::Subquery || kind == ModelExprKind::Exists) return false;
  if ((kind == ModelExprKind::In || kind == ModelExprKind::Quantified) && rexExprSubqueryId(plan, ref) != 0)
    return false;
  if (const auto b = rexBindingInfo(plan, ref); b && b->scope != innerQueryId) return false;
  if (kind == ModelExprKind::Name) {
    const auto col = boundScalarColumn(plan, ref);
    return col && hasSingleOutput(innerSource, *col);
  }
  const auto ops = rexExprOperands(plan, ref);
  if (kind == ModelExprKind::Call) {
    if (fl.hasWindow || fl.hasWithinGroup) return false;
    const auto builtin = builtinOperator(plan.program.sourceDialect, rexExprName(plan, ref),
                                         rexExprNameQuoted(plan, ref), ops.size());
    if (!builtin || builtin->mayThrow || rexCallVolatility(plan, ref) != FunctionVolatility::Immutable)
      return false;
  }
  for (const auto op : ops) {
    if (!isPureInnerExpression(plan, rexForChildExpr(plan, ref, op), innerQueryId, innerSource, depth + 1))
      return false;
  }
  return true;
}

struct CorrEq {
  QueryId query = 0;
  ExprId outerExprId = 0;
  ExprId innerExprId = 0;
  ColumnRef outerCol;
  ColumnRef innerCol;
};

std::optional<CorrEq> matchCorrelatedEq(LogicalPlan &plan, RexId predRef,
                                        QueryId outerQueryId, const RelNode &leftNode,
                                        const RelNode &innerSource) {
  const auto ops = rexExprOperands(plan, predRef);
  if (rexExprKind(plan, predRef) != ModelExprKind::Binary || rexExprOpValue(plan, predRef) != "=" || ops.size() != 2)
    return {};
  const QueryId qid = rexProvenance(plan, predRef).first;
  const RexId lhs = rexForChildExpr(plan, predRef, ops[0]);
  const RexId rhs = rexForChildExpr(plan, predRef, ops[1]);
  auto tryPair = [&](RexId oRef, RexId iRef) -> std::optional<CorrEq> {
    const auto oCol = scopedScalarColumn(plan, oRef, outerQueryId);
    const auto iCol = boundScalarColumn(plan, iRef);
    if (!oCol || !iCol) return {};
    if (!hasSingleOutput(leftNode, *oCol) || !hasSingleOutput(innerSource, *iCol)) return {};
    const auto &oType = plan.program.types.get(rexExprSqlType(plan, oRef));
    const auto &iType = plan.program.types.get(rexExprSqlType(plan, iRef));
    if (oType.family == TypeFamily::Unknown || oType.family == TypeFamily::Null || oType.family != iType.family)
      return {};
    return CorrEq{qid, rexProvenance(plan, oRef).second, rexProvenance(plan, iRef).second, *oCol, *iCol};
  };
  if (auto eq = tryPair(lhs, rhs))
    return eq;
  return tryPair(rhs, lhs);
}

std::string classifyAggregateName(const LogicalPlan &plan, const ModelExpression &expr) {
  if (expr.kind != ModelExprKind::Call || expr.operands.size() != 1 || expr.distinct ||
      expr.extraOrEmpty().window || expr.extraOrEmpty().withinGroup)
    return {};
  if (const auto builtin =
          builtinOperator(plan.program.sourceDialect, expr.name, expr.nameQuoted, 1)) {
    if (builtin->kind != RoutineKind::Aggregate)
      return {};
    return upperAscii(builtin->name);
  }
  if (!expr.name.empty())
    return upperAscii(expr.name.back());
  return {};
}

std::optional<std::pair<ColumnRef, ExprId>> makeSyntheticColumn(
    LogicalPlan &plan, PlannerContext &c, QueryId outerQueryId,
    ValueType vtype, TypeId sqlType, SourceRange origin, std::string_view prefix) {
  if (!outerQueryId || outerQueryId > plan.program.queries.size())
    return {};
  auto &owner = plan.program.queries[outerQueryId - 1];
  if (owner.tables.size() >= 256 || owner.expressions.size() >= c.options.maxNodes)
    return {};
  const std::size_t ordinal = owner.tables.size();
  const std::string name = std::string(prefix) + std::to_string(ordinal);
  auto definition = std::make_shared<TableDefinition>();
  definition->name = name;
  ColumnDefinition colDef;
  colDef.name = name;
  colDef.type = vtype;
  colDef.sqlType = std::make_shared<const SqlType>(plan.program.types.get(sqlType));
  definition->columns.push_back(std::move(colDef));
  ModelTable binding;
  binding.pseudo = true;
  binding.definition = std::move(definition);
  ModelExpression key;
  key.kind = ModelExprKind::Name;
  key.origin = origin;
  key.name = {name};
  key.nameQuoted = {true};
  key.type = vtype;
  key.sqlType = sqlType;
  key.binding = ColumnBinding{ordinal, 0, outerQueryId};
  c.charge(sizeof(ModelTable) + sizeof(TableDefinition) + sizeof(ColumnDefinition) +
           sizeof(ModelExpression) + 4 * name.size() + 64);
  owner.tables.push_back(std::move(binding));
  const ExprId exprId = static_cast<ExprId>(owner.expressions.size());
  owner.expressions.push_back(std::move(key));
  return std::pair<ColumnRef, ExprId>{ColumnRef{outerQueryId, ordinal, name}, exprId};
}

std::optional<RelNode> makeOutputRestoreProject(
    LogicalPlan &plan, PlannerContext &c, QueryId outerQueryId,
    SourceRange origin, RelId inputId, const std::vector<ColumnRef> &targetOutputs) {
  if (!outerQueryId || outerQueryId > plan.program.queries.size())
    return {};
  auto &owner = plan.program.queries[outerQueryId - 1];
  RelNode proj;
  proj.kind = RelKind::Project;
  proj.query = outerQueryId;
  proj.origin = origin;
  proj.inputs = {inputId};
  proj.outputs = targetOutputs;
  for (const auto &col : targetOutputs) {
    if (col.query != outerQueryId || col.table >= owner.tables.size())
      return {};
    ExprId matched = 0;
    for (ExprId i = 1; i < owner.expressions.size(); ++i) {
      const auto &e = owner.expressions[i];
      if (e.kind == ModelExprKind::Name && !e.localSymbol && !e.outputColumn && e.binding &&
          e.binding->scope == col.query && e.binding->table == col.table) {
        const auto resolved = resolveColumn(plan, rexForModelExpr(plan, outerQueryId, i));
        if (resolved && same(*resolved, col)) {
          matched = i;
          break;
        }
      }
    }
    if (!matched) {
      const auto &tbl = owner.tables[col.table];
      if (!tbl.definition)
        return {};
      std::optional<std::size_t> colIdx;
      for (std::size_t k = 0; k < tbl.definition->columns.size(); ++k) {
        if (tbl.definition->columns[k].name == col.name) {
          colIdx = k;
          break;
        }
      }
      if (!colIdx || owner.expressions.size() >= c.options.maxNodes)
        return {};
      const auto &cdef = tbl.definition->columns[*colIdx];
      ModelExpression refExpr;
      refExpr.kind = ModelExprKind::Name;
      refExpr.origin = origin;
      refExpr.name = {cdef.name};
      refExpr.type = cdef.type;
      if (cdef.sqlType)
        refExpr.sqlType = plan.program.types.intern(*cdef.sqlType);
      refExpr.binding = ColumnBinding{col.table, *colIdx, outerQueryId};
      c.charge(sizeof(ModelExpression) + cdef.name.size());
      matched = static_cast<ExprId>(owner.expressions.size());
      owner.expressions.push_back(std::move(refExpr));
    }
    proj.rexKeys.push_back(rexForModelExpr(plan, outerQueryId, matched));
  }
  return proj;
}

bool exprReferencesQuery(const ModelSelect &q, ExprId root, QueryId targetQuery,
                         std::size_t depth = 0) {
  if (!root || root >= q.expressions.size() || depth > 48)
    return false;
  const auto &e = q.expressions[root];
  if (e.query == targetQuery)
    return true;
  for (const ExprId op : e.operands) {
    if (exprReferencesQuery(q, op, targetQuery, depth + 1))
      return true;
  }
  return false;
}

std::optional<std::size_t> findOutputOrdinal(const std::vector<ColumnRef> &outputs,
                                             const ColumnRef &target) {
  for (std::size_t i = 0; i < outputs.size(); ++i) {
    if (same(outputs[i], target))
      return i;
  }
  return {};
}

bool isOrExpression(const ModelExpression &e) {
  return e.kind == ModelExprKind::Binary && e.value == "OR" && e.operands.size() == 2;
}

std::optional<ExprId> cloneReplacingSubquery(ModelSelect &q, PlannerContext &c,
                                             ExprId root, ExprId targetSubq,
                                             ExprId replacement, std::size_t maxNodes,
                                             std::size_t depth = 0) {
  if (!root || root >= q.expressions.size() || depth > 48)
    return {};
  if (root == targetSubq)
    return replacement;
  const ModelExpression copy = q.expressions[root];
  bool changed = false;
  std::vector<ExprId> newOps = copy.operands;
  for (std::size_t i = 0; i < newOps.size(); ++i) {
    const auto repl = cloneReplacingSubquery(q, c, newOps[i], targetSubq, replacement,
                                             maxNodes, depth + 1);
    if (!repl)
      return {};
    if (*repl != newOps[i]) {
      newOps[i] = *repl;
      changed = true;
    }
  }
  if (!changed)
    return root;
  if (q.expressions.size() >= maxNodes)
    return {};
  ModelExpression cloned = copy;
  cloned.operands = std::move(newOps);
  c.charge(sizeof(ModelExpression) + cloned.operands.size() * sizeof(ExprId));
  const ExprId newId = static_cast<ExprId>(q.expressions.size());
  q.expressions.push_back(std::move(cloned));
  return newId;
}

// Find a single EXISTS/NOT EXISTS/IN/NOT IN subquery nested strictly inside an OR tree.
void collectSubqueriesInOrBranch(const ModelSelect &q, ExprId root, bool insideOr,
                                 std::vector<ExprId> &out, std::size_t depth = 0) {
  if (!root || root >= q.expressions.size() || depth > 32)
    return;
  const auto &e = q.expressions[root];
  if (insideOr && (e.kind == ModelExprKind::Exists || e.kind == ModelExprKind::In ||
                   e.kind == ModelExprKind::Quantified) && e.query != 0) {
    out.push_back(root);
    return;
  }
  const bool nextInsideOr = insideOr || isOrExpression(e);
  if (!nextInsideOr)
    return;
  for (const ExprId op : e.operands)
    collectSubqueriesInOrBranch(q, op, true, out, depth + 1);
}

} // namespace

RelId HepPlanner::decorrelateOrSubquery(RelId id, const RelNode &where) {
  if (where.kind != RelKind::Filter || where.inputs.size() != 2 ||
      where.rexPredicates.empty() || where.rexPredicates.size() > 64)
    return id;
  if (where.query == 0 || where.query > plan.program.queries.size())
    return id;
  const auto &outer = modelQuery(plan, where.query);
  if (outer.kind != StatementKind::Select)
    return id;
  const RelId leftId = where.inputs[0];
  const auto &left = plan.nodes.at(leftId);
  const auto &dependency = plan.nodes.at(where.inputs[1]);
  if (left.query != outer.id || !columns(where.outputs, left.outputs) ||
      properties(leftId).mayHaveEffects ||
      dependency.kind != RelKind::Subquery || !dependency.scalar ||
      dependency.inputs.size() != 1)
    return id;

  const QueryId depQuery = plan.nodes.at(dependency.inputs.front()).query;
  std::optional<std::size_t> matchedPredIdx;
  ExprId targetSubqId = 0;
  for (std::size_t i = 0; i < where.rexPredicates.size(); ++i) {
    const RexId topRef = where.rexPredicates[i];
    const auto [topQ, topE] = rexProvenance(plan, topRef);
    if (topQ != outer.id || !isOrExpression(outer.expressions.at(topE))) continue;
    std::vector<ExprId> candidates;
    collectSubqueriesInOrBranch(outer, topE, false, candidates);
    for (const ExprId candId : candidates) {
      if (outer.expressions[candId].query == depQuery) {
        matchedPredIdx = i;
        targetSubqId = candId;
        break;
      }
    }
    if (matchedPredIdx)
      break;
  }
  if (!matchedPredIdx || !targetSubqId)
    return id;

  // Ensure no other predicate references depQuery.
  for (std::size_t i = 0; i < where.rexPredicates.size(); ++i) {
    if (i == *matchedPredIdx)
      continue;
    const auto [pq, pe] = rexProvenance(plan, where.rexPredicates[i]);
    if (pq == outer.id && exprReferencesQuery(outer, pe, depQuery))
      return id;
  }

  const ModelExpression subqCopy = outer.expressions[targetSubqId];
  const auto &inner = modelQuery(plan, depQuery);
  if (inner.kind != StatementKind::Select || inner.distinct || inner.limit || inner.offset ||
      inner.having || inner.setOperation || !inner.groupBy.empty() ||
      !inner.groupingSets.empty() || !inner.orderBy.empty() || !inner.ctes.empty() ||
      inner.tables.size() != 1)
    return id;

  RelNode markJoin;
  markJoin.kind = RelKind::MarkJoin;
  markJoin.query = outer.id;
  markJoin.origin = where.origin;
  bool negateMark = false;

  if (subqCopy.kind == ModelExprKind::Exists && dependency.correlated) {
    if (inner.scope.parent != outer.id)
      return id;
    const auto &innerProj = plan.nodes.at(dependency.inputs.front());
    if (innerProj.kind != RelKind::Project || innerProj.query != inner.id ||
        innerProj.inputs.size() != 1 || innerProj.rexKeys.size() != 1)
      return id;
    const auto &restriction = plan.nodes.at(innerProj.inputs.front());
    if (restriction.kind != RelKind::Filter || restriction.query != inner.id ||
        restriction.inputs.size() != 1 || restriction.rexPredicates.size() != 1)
      return id;
    const RelId rightId = restriction.inputs.front();
    const auto &right = plan.nodes.at(rightId);
    if (right.kind != RelKind::Scan || right.query != inner.id || !right.table ||
        properties(rightId).mayHaveEffects)
      return id;
    const auto eqKeys =
        correlatedIntegerEqualityKey(plan, restriction.rexPredicates.front(), outer.id);
    if (!eqKeys)
      return id;
    markJoin.inputs = {leftId, rightId};
    markJoin.rexPredicates = restriction.rexPredicates;
    markJoin.membershipKeys = *eqKeys;
    markJoin.distinct = false; // 2VL EXISTS mark
  } else if ((subqCopy.kind == ModelExprKind::In || subqCopy.kind == ModelExprKind::Quantified) &&
             !dependency.correlated && subqCopy.operands.size() == 1 &&
             inner.projections.size() == 1 && (!inner.where || postgresSemantics)) {
    const bool isIn = (subqCopy.kind == ModelExprKind::In && subqCopy.value == "IN") ||
                      (subqCopy.kind == ModelExprKind::Quantified &&
                       (subqCopy.value == "= ANY" || subqCopy.value == "= SOME"));
    const bool isNotIn = (subqCopy.kind == ModelExprKind::In && subqCopy.value == "NOT IN") ||
                         (subqCopy.kind == ModelExprKind::Quantified &&
                          (subqCopy.value == "<> ALL" || subqCopy.value == "!= ALL"));
    if (!isIn && !isNotIn)
      return id;
    RelId rightId = dependency.inputs.front();
    if (plan.nodes.at(rightId).kind == RelKind::Project &&
        plan.nodes.at(rightId).inputs.size() == 1)
      rightId = plan.nodes.at(rightId).inputs.front();
    const auto &right = plan.nodes.at(rightId);
    const bool safeRight = right.kind == RelKind::Scan ? !properties(rightId).mayHaveEffects
                                                       : postgresSemantics && safeMembershipInputFilter(right);
    if (right.query != inner.id || !safeRight)
      return id;
    markJoin.inputs = {leftId, rightId};
    markJoin.rexPredicates = {rexForModelExpr(plan, outer.id, targetSubqId)};
    markJoin.membershipKeys = JoinKeyPair{
        rexForModelExpr(plan, outer.id, subqCopy.operands.front()),
        rexForModelExpr(plan, inner.id, inner.projections.front().expression)};
    markJoin.distinct = true; // 3VL IN mark
    negateMark = isNotIn;
  } else {
    return id;
  }

  if (!membershipColumns(plan, markJoin))
    return id;

  const QueryId outerId = outer.id;
  const auto leftOutputs = left.outputs;
  const auto targetOutputs = where.outputs;
  const auto origPreds = where.rexPredicates;
  const SourceRange whereOrigin = where.origin;
  const TypeId boolTypeId =
      plan.program.types.intern(categoryType(ValueType::Boolean, Nullability::Unknown));
  const TypeId notNullBoolTypeId =
      plan.program.types.intern(categoryType(ValueType::Boolean, Nullability::NotNull));

  const auto markCol = makeSyntheticColumn(
      plan, c, outerId, ValueType::Boolean,
      markJoin.distinct ? boolTypeId : notNullBoolTypeId, whereOrigin, "quesail_mark_");
  if (!markCol)
    return id;
  const auto [markField, markExprId] = *markCol;

  markJoin.outputs = leftOutputs;
  markJoin.outputs.push_back(markField);

  auto &outerMut = plan.program.queries[outerId - 1];
  ExprId replacementId = markExprId;
  if (negateMark) {
    if (outerMut.expressions.size() >= c.options.maxNodes)
      return id;
    ModelExpression notExpr;
    notExpr.kind = ModelExprKind::Unary;
    notExpr.value = "NOT";
    notExpr.origin = subqCopy.origin;
    notExpr.type = ValueType::Boolean;
    notExpr.sqlType = boolTypeId;
    notExpr.operands = {markExprId};
    c.charge(sizeof(ModelExpression) + sizeof(ExprId) + 3);
    replacementId = static_cast<ExprId>(outerMut.expressions.size());
    outerMut.expressions.push_back(std::move(notExpr));
  }

  const auto newOrExpr = cloneReplacingSubquery(
      outerMut, c, rexProvenance(plan, origPreds[*matchedPredIdx]).second, targetSubqId, replacementId,
      c.options.maxNodes);
  if (!newOrExpr)
    return id;
  // Bail out if the same subquery query ID appeared twice inside the OR expression.
  if (exprReferencesQuery(outerMut, *newOrExpr, depQuery))
    return id;

  const auto markOutputs = markJoin.outputs;
  const RelId markJoinId = append(std::move(markJoin));

  auto updatedPreds = origPreds;
  updatedPreds[*matchedPredIdx] = rexForModelExpr(plan, outerId, *newOrExpr);
  RelNode postFilter;
  postFilter.kind = RelKind::Filter;
  postFilter.query = outerId;
  postFilter.origin = whereOrigin;
  postFilter.inputs = {markJoinId};
  postFilter.outputs = markOutputs;
  postFilter.rexPredicates = std::move(updatedPreds);
  const RelId postFilterId = append(std::move(postFilter));

  auto restore = makeOutputRestoreProject(plan, c, outerId, whereOrigin, postFilterId, targetOutputs);
  if (!restore)
    return id;
  return append(std::move(*restore));
}

RelId HepPlanner::unnestScalarProjection(RelId id, const RelNode &project) {
  if (project.kind != RelKind::Project || project.inputs.size() < 2 ||
      project.rexKeys.empty() || project.rexKeys.size() != project.outputs.size())
    return id;
  if (project.query == 0 || project.query > plan.program.queries.size())
    return id;
  const auto &outer = modelQuery(plan, project.query);
  if (outer.kind != StatementKind::Select)
    return id;
  const RelId leftId = project.inputs[0];
  const auto &left = plan.nodes.at(leftId);
  if (left.query != outer.id || properties(leftId).mayHaveEffects)
    return id;

  std::optional<std::size_t> matchedDepIdx;
  QueryId innerId = 0;
  std::vector<std::size_t> matchedSlots;
  for (std::size_t depIdx = 1; depIdx < project.inputs.size(); ++depIdx) {
    const auto &dep = plan.nodes.at(project.inputs[depIdx]);
    if (dep.kind != RelKind::Subquery || !dep.scalar || !dep.correlated ||
        dep.inputs.size() != 1)
      continue;
    const QueryId candInner = plan.nodes.at(dep.inputs[0]).query;
    std::vector<std::size_t> slots;
    bool embeddedElsewhere = false;
    for (std::size_t s = 0; s < project.rexKeys.size(); ++s) {
      const RexId kRef = project.rexKeys[s];
      const auto [kq, ke] = rexProvenance(plan, kRef);
      if (kq != outer.id) continue;
      if (rexExprKind(plan, kRef) == ModelExprKind::Subquery && rexExprSubqueryId(plan, kRef) == candInner) {
        slots.push_back(s);
      } else if (exprReferencesQuery(outer, ke, candInner)) {
        embeddedElsewhere = true;
        break;
      }
    }
    if (!embeddedElsewhere && !slots.empty()) {
      matchedDepIdx = depIdx;
      innerId = candInner;
      matchedSlots = std::move(slots);
      break;
    }
  }
  if (!matchedDepIdx || !innerId)
    return id;

  const auto &inner = modelQuery(plan, innerId);
  if (inner.kind != StatementKind::Select || inner.scope.parent != outer.id ||
      inner.distinct || inner.limit || inner.offset || inner.having ||
      inner.setOperation || !inner.groupBy.empty() || !inner.groupingSets.empty() ||
      !inner.orderBy.empty() || !inner.ctes.empty() ||
      inner.tables.size() != 1 || inner.projections.size() != 1)
    return id;

  const auto &dep = plan.nodes.at(project.inputs[*matchedDepIdx]);
  const auto &innerProject = plan.nodes.at(dep.inputs[0]);
  if (innerProject.kind != RelKind::Project || innerProject.query != innerId ||
      innerProject.inputs.size() != 1 || innerProject.rexKeys.size() != 1)
    return id;
  const RexId aggRef = innerProject.rexKeys.front();
  const auto [aggQ, aggE] = rexProvenance(plan, aggRef);
  const auto aggCallExpr = modelQuery(plan, aggQ).expressions.at(aggE);
  const std::string fn = classifyAggregateName(plan, aggCallExpr);
  const bool isNullOnEmptyAgg = (fn == "MAX" || fn == "MIN" || fn == "SUM" || fn == "AVG");
  const bool isCountAgg = (fn == "COUNT");
  if (!isNullOnEmptyAgg && !isCountAgg)
    return id;

  const auto &innerAgg = plan.nodes.at(innerProject.inputs[0]);
  if (innerAgg.kind != RelKind::Aggregate || innerAgg.query != innerId ||
      innerAgg.distinct || !innerAgg.rexKeys.empty() || !innerAgg.rexGroupingSets.empty() ||
      innerAgg.inputs.size() != 1)
    return id;
  const auto &innerFilter = plan.nodes.at(innerAgg.inputs[0]);
  if (innerFilter.kind != RelKind::Filter || innerFilter.query != innerId ||
      innerFilter.inputs.size() != 1 || innerFilter.rexPredicates.empty())
    return id;
  const RelId innerSourceId = innerFilter.inputs[0];
  const auto &innerSource = plan.nodes.at(innerSourceId);
  if (innerSource.query != innerId || properties(innerSourceId).mayHaveEffects)
    return id;

  const RexId aggArgRef = rexForModelExpr(plan, innerId, aggCallExpr.operands.front());
  const bool isCountStar = isCountAgg && rexExprKind(plan, aggArgRef) == ModelExprKind::Star;
  if (!isCountStar && !isPureInnerExpression(plan, aggArgRef, innerId, innerSource))
    return id;

  std::vector<std::size_t> corrPredIdxs;
  std::vector<CorrEq> corrEqs;
  std::vector<std::size_t> localInnerPredIdxs;
  const auto filterPredsCopy = innerFilter.rexPredicates;
  for (std::size_t pi = 0; pi < filterPredsCopy.size(); ++pi) {
    c.stop();
    const RexId pRef = filterPredsCopy[pi];
    if (!rexBelongsToQuery(plan, pRef, innerId)) return id;
    if (const auto eq = matchCorrelatedEq(plan, pRef, outer.id, left, innerSource)) {
      corrPredIdxs.push_back(pi);
      corrEqs.push_back(*eq);
    } else if (isPureInnerExpression(plan, pRef, innerId, innerSource)) {
      localInnerPredIdxs.push_back(pi);
    } else {
      return id;
    }
  }
  if (corrPredIdxs.empty())
    return id;

  const QueryId outerId = outer.id;
  const auto leftOutputs = left.outputs;
  const auto innerSourceOutputs = innerSource.outputs;
  const SourceRange innerFilterOrigin = innerFilter.origin;
  const SourceRange innerAggOrigin = innerAgg.origin;
  const SourceRange innerProjOrigin = innerProject.origin;
  const ModelExpression aggCallCopy = aggCallExpr;
  RelNode updatedProj = project;

  RelId innerInputId = innerSourceId;
  if (!localInnerPredIdxs.empty()) {
    RelNode localFilter;
    localFilter.kind = RelKind::Filter;
    localFilter.query = innerId;
    localFilter.origin = innerFilterOrigin;
    localFilter.inputs = {innerSourceId};
    localFilter.outputs = innerSourceOutputs;
    for (const auto pi : localInnerPredIdxs)
      localFilter.rexPredicates.push_back(filterPredsCopy[pi]);
    innerInputId = append(std::move(localFilter));
  }

  std::vector<RexId> groupKeys;
  std::vector<ColumnRef> groupCols;
  for (const auto &eq : corrEqs) {
    const bool seen = std::any_of(groupCols.begin(), groupCols.end(),
                                  [&](const ColumnRef &col) { return same(col, eq.innerCol); });
    if (!seen) {
      groupKeys.push_back(rexForModelExpr(plan, eq.query, eq.innerExprId));
      groupCols.push_back(eq.innerCol);
    }
  }

  RelNode newAgg;
  newAgg.kind = RelKind::Aggregate;
  newAgg.query = innerId;
  newAgg.origin = innerAggOrigin;
  newAgg.inputs = {innerInputId};
  newAgg.outputs = innerSourceOutputs;
  newAgg.rexKeys = groupKeys;
  const RelId newAggId = append(std::move(newAgg));

  const auto aggCol = makeSyntheticColumn(
      plan, c, outerId, aggCallCopy.type, aggCallCopy.sqlType, aggCallCopy.origin,
      "quesail_scalar_agg_");
  if (!aggCol)
    return id;
  const auto [aggField, aggRefExprId] = *aggCol;

  RelNode newInnerProj;
  newInnerProj.kind = RelKind::Project;
  newInnerProj.query = innerId;
  newInnerProj.origin = innerProjOrigin;
  newInnerProj.inputs = {newAggId};
  newInnerProj.rexKeys = groupKeys;
  newInnerProj.rexKeys.push_back(aggRef);
  newInnerProj.outputs = groupCols;
  newInnerProj.outputs.push_back(aggField);
  const auto innerProjOutputs = newInnerProj.outputs;
  const RelId newInnerProjId = append(std::move(newInnerProj));

  RelNode leftJoin;
  leftJoin.kind = RelKind::Join;
  leftJoin.join = JoinKind::Left;
  leftJoin.correlated = false;
  leftJoin.query = outerId;
  leftJoin.origin = updatedProj.origin;
  leftJoin.inputs = {leftId, newInnerProjId};
  leftJoin.outputs = leftOutputs;
  leftJoin.outputs.insert(leftJoin.outputs.end(), innerProjOutputs.begin(), innerProjOutputs.end());
  // Populate self-contained Rex predicates directly for single-track rendering.
  for (const auto &eq : corrEqs) {
    const auto lOrd = findOutputOrdinal(leftOutputs, eq.outerCol);
    const auto rOrd = findOutputOrdinal(innerProjOutputs, eq.innerCol);
    if (!lOrd || !rOrd)
      continue;
    RexNode lRef;
    lRef.kind = RexKind::InputRef;
    lRef.inputOrdinal = *lOrd;
    lRef.column = eq.outerCol;
    RexNode rRef;
    rRef.kind = RexKind::InputRef;
    rRef.inputOrdinal = leftOutputs.size() + *rOrd;
    rRef.column = eq.innerCol;
    RexNode eqNode;
    eqNode.kind = RexKind::Binary;
    eqNode.text = "=";
    eqNode.args = {plan.rex.intern(std::move(lRef)), plan.rex.intern(std::move(rRef))};
    eqNode.origin = updatedProj.origin;
    leftJoin.rexPredicates.push_back(plan.rex.intern(std::move(eqNode)));
  }
  const RelId leftJoinId = append(std::move(leftJoin));

  ExprId replacementExprId = aggRefExprId;
  if (isCountAgg) {
    // Strict COUNT-bug fix: LEFT JOIN emits NULL for unmatched groups; wrap with
    // CASE WHEN agg IS NULL THEN 0 ELSE agg END so COUNT returns 0.
    auto &outerMut = plan.program.queries[outerId - 1];
    if (outerMut.expressions.size() + 3 > c.options.maxNodes)
      return id;
    const TypeId boolTypeId =
        plan.program.types.intern(categoryType(ValueType::Boolean, Nullability::NotNull));
    ModelExpression isNullExpr;
    isNullExpr.kind = ModelExprKind::IsNull;
    isNullExpr.value = "IS NULL";
    isNullExpr.origin = aggCallCopy.origin;
    isNullExpr.type = ValueType::Boolean;
    isNullExpr.sqlType = boolTypeId;
    isNullExpr.operands = {aggRefExprId};
    const ExprId isNullId = static_cast<ExprId>(outerMut.expressions.size());
    outerMut.expressions.push_back(std::move(isNullExpr));

    ModelExpression zeroLit;
    zeroLit.kind = ModelExprKind::Number;
    zeroLit.value = "0";
    zeroLit.origin = aggCallCopy.origin;
    zeroLit.type = ValueType::Integer;
    zeroLit.sqlType = aggCallCopy.sqlType;
    const ExprId zeroId = static_cast<ExprId>(outerMut.expressions.size());
    outerMut.expressions.push_back(std::move(zeroLit));

    ModelExpression caseExpr;
    caseExpr.kind = ModelExprKind::Case;
    caseExpr.value = "searched";
    caseExpr.origin = aggCallCopy.origin;
    caseExpr.type = ValueType::Integer;
    caseExpr.sqlType = aggCallCopy.sqlType;
    caseExpr.operands = {isNullId, zeroId, aggRefExprId};
    c.charge(3 * sizeof(ExprId) + 3 * sizeof(ModelExpression) + 16);
    replacementExprId = static_cast<ExprId>(outerMut.expressions.size());
    outerMut.expressions.push_back(std::move(caseExpr));
  }

  updatedProj.inputs[0] = leftJoinId;
  updatedProj.inputs.erase(updatedProj.inputs.begin() + static_cast<std::ptrdiff_t>(*matchedDepIdx));
  const RexId replRex = rexForModelExpr(plan, outerId, replacementExprId);
  for (const std::size_t slot : matchedSlots)
    updatedProj.rexKeys[slot] = replRex;
  return append(std::move(updatedProj));
}

} // namespace quesail::sql::optimizer::detail
