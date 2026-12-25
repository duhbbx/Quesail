#include "rex_model_bridge.hpp"
#include "optimizer_internal.hpp"
#include "quesail/sql/optimizer/rex_lowering.hpp"
#include <stdexcept>

namespace quesail::sql::optimizer {
namespace {

bool validRef(const LogicalPlan &plan, ExpressionRef ref) {
  return ref.query > 0 && ref.query <= plan.program.queries.size() &&
         ref.expression > 0 &&
         ref.expression < plan.program.queries[ref.query - 1].expressions.size();
}

} // namespace

compiler::QueryId rexQueryId(const LogicalPlan &plan, RexId id) {
  return plan.rex.get(id).modelRef.query;
}

compiler::ExprId rexExprId(const LogicalPlan &plan, RexId id) {
  return plan.rex.get(id).modelRef.expression;
}

bool rexSameRef(const LogicalPlan &plan, RexId a, RexId b) {
  if (a == b) return true;
  if (!a || !b) return false;
  const auto &na = plan.rex.get(a);
  const auto &nb = plan.rex.get(b);
  if (na.modelRef.query && nb.modelRef.query) {
    return na.modelRef.query == nb.modelRef.query &&
           na.modelRef.expression == nb.modelRef.expression;
  }
  return plan.rex.structurallyEqual(a, b);
}

bool rexRefsEqual(const LogicalPlan &plan, const std::vector<RexId> &a,
                  const std::vector<RexId> &b) {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (!rexSameRef(plan, a[i], b[i])) return false;
  }
  return true;
}

const compiler::ModelExpression &rexModelExpr(const LogicalPlan &plan, RexId id) {
  return modelExpression(plan, plan.rex.get(id).modelRef);
}

const compiler::ModelExpression *rexTryModelExpr(const LogicalPlan &plan, RexId id) {
  if (!id) return nullptr;
  const ExpressionRef ref = plan.rex.get(id).modelRef;
  if (!validRef(plan, ref)) return nullptr;
  return &modelExpression(plan, ref);
}

const compiler::ModelSelect &rexModelQuery(const LogicalPlan &plan, RexId id) {
  const compiler::QueryId qid = rexQueryId(plan, id);
  if (!qid || qid > plan.program.queries.size())
    throw std::out_of_range("invalid optimizer query reference");
  return plan.program.queries[qid - 1];
}

RexId rexForModelExpr(LogicalPlan &plan, compiler::QueryId query, compiler::ExprId expr,
                      const std::vector<ColumnRef> &inputs) {
  (void)inputs;
  if (!query || !expr || query > plan.program.queries.size()) return 0;
  const auto &q = plan.program.queries[query - 1];
  if (expr >= q.expressions.size()) return 0;
  if (plan.rex.nodes.empty()) plan.rex.nodes.emplace_back();
  RexNode refNode;
  refNode.kind = RexKind::ModelRef;
  refNode.modelRef = ExpressionRef{query, expr};
  refNode.sqlType = q.expressions[expr].sqlType;
  refNode.origin = q.expressions[expr].origin;
  plan.rex.nodes.push_back(std::move(refNode));
  return static_cast<RexId>(plan.rex.nodes.size() - 1);
}

RexId rexLowerModelExpr(LogicalPlan &plan, compiler::QueryId query, compiler::ExprId expr,
                        const std::vector<ColumnRef> &inputs) {
  if (!query || !expr || query > plan.program.queries.size()) return 0;
  const auto &q = plan.program.queries[query - 1];
  if (expr >= q.expressions.size()) return 0;
  const ExpressionRef ref{query, expr};
  if (plan.rex.nodes.empty()) plan.rex.nodes.emplace_back();
  if (optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql &&
      !postgresOperatorsUnshadowed(plan, query)) {
    return rexForModelExpr(plan, query, expr, inputs);
  }
  RexId lowered = lowerExpressionExtended(plan, ref, inputs, 0);
  if (lowered && lowered < plan.rex.nodes.size()) {
    const auto &existing = plan.rex.nodes[lowered];
    if (existing.modelRef.query == query && existing.modelRef.expression == expr) {
      return lowered;
    }
    RexNode copy = existing;
    copy.modelRef = ref;
    copy.sqlType = q.expressions[expr].sqlType;
    copy.origin = q.expressions[expr].origin;
    plan.rex.nodes.push_back(std::move(copy));
    return static_cast<RexId>(plan.rex.nodes.size() - 1);
  }
  return rexForModelExpr(plan, query, expr, inputs);
}

RexId rexForChildExpr(LogicalPlan &plan, RexId parent, compiler::ExprId childExpr,
                      const std::vector<ColumnRef> &inputs) {
  const compiler::QueryId qid = rexQueryId(plan, parent);
  if (!qid || !childExpr) return 0;
  return rexForModelExpr(plan, qid, childExpr, inputs);
}

RexId rexForOperand(LogicalPlan &plan, RexId parent, std::size_t operandIndex,
                    const std::vector<ColumnRef> &inputs) {
  const auto *e = rexTryModelExpr(plan, parent);
  if (!e || operandIndex >= e->operands.size()) return 0;
  return rexForChildExpr(plan, parent, e->operands[operandIndex], inputs);
}

compiler::TypeId rexExprSqlType(const LogicalPlan &plan, RexId id) {
  if (const auto *e = rexTryModelExpr(plan, id)) return e->sqlType;
  return plan.rex.get(id).sqlType;
}

compiler::SourceRange rexExprOrigin(const LogicalPlan &plan, RexId id) {
  if (const auto *e = rexTryModelExpr(plan, id)) return e->origin;
  return plan.rex.get(id).origin;
}

compiler::ModelExprKind rexExprKind(const LogicalPlan &plan, RexId id) {
  if (const auto *e = rexTryModelExpr(plan, id)) return e->kind;
  return compiler::ModelExprKind::Null;
}

std::vector<RexId> rexLowerExprList(LogicalPlan &plan, compiler::QueryId query,
                                    const std::vector<compiler::ExprId> &exprs,
                                    const std::vector<ColumnRef> &inputs) {
  std::vector<RexId> out;
  out.reserve(exprs.size());
  for (const auto eid : exprs) out.push_back(rexForModelExpr(plan, query, eid, inputs));
  return out;
}

bool rexHasSubquery(const LogicalPlan &plan, RexId id) {
  const auto *e = rexTryModelExpr(plan, id);
  if (!e) return false;
  return e->query != 0 || e->kind == compiler::ModelExprKind::Subquery ||
         e->kind == compiler::ModelExprKind::Exists;
}

bool rexIsSelfContained(const LogicalPlan &plan, RexId id) {
  return id != 0 && !plan.rex.containsModelRef(id);
}

} // namespace quesail::sql::optimizer
