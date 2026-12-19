#include "hep_internal.hpp"
#include "quesail/sql/optimizer/rex_equivalence.hpp"

namespace quesail::sql::optimizer::detail {
namespace {

bool filterAlreadyHasRex(const LogicalPlan &plan, const RelNode &node, RexId candidate) {
  if (node.kind != RelKind::Filter) return false;
  for (const RexId existing : node.rexPredicates) {
    if (existing == candidate || plan.rex.structurallyEqual(existing, candidate))
      return true;
  }
  return false;
}

std::vector<RexId> filterNewPredicates(const LogicalPlan &plan,
                                       const RelNode &targetInput,
                                       const std::vector<RexId> &candidates) {
  std::vector<RexId> fresh;
  for (const RexId cand : candidates) {
    if (cand == 0) continue;
    const auto &cn = plan.rex.get(cand);
    // Avoid pushing bare tautologies or predicates already present on target filter.
    if (cn.kind == RexKind::Boolean && cn.boolValue) continue;
    if (filterAlreadyHasRex(plan, targetInput, cand)) continue;
    bool dup = false;
    for (const RexId kept : fresh) {
      if (kept == cand || plan.rex.structurallyEqual(kept, cand)) {
        dup = true;
        break;
      }
    }
    if (!dup) fresh.push_back(cand);
  }
  return fresh;
}

} // namespace

RelId HepPlanner::applyRexJoinEquivalencePushdown(RelId id, const RelNode &join) {
  if (join.kind != RelKind::Join || join.join != compiler::JoinKind::Inner ||
      join.inputs.size() != 2 || join.correlated || join.scalar ||
      join.rexPredicates.empty() || plan.rex.size() >= 32768) {
    return id;
  }
  const RelNode &leftNode = plan.nodes.at(join.inputs[0]);
  const RelNode &rightNode = plan.nodes.at(join.inputs[1]);
  RexSimplifyContext joinCtx = buildRexCtx(join.inputs[0]);
  const RexSimplifyContext rCtx = buildRexCtx(join.inputs[1]);
  joinCtx.nonNullInputs.insert(joinCtx.nonNullInputs.end(),
                               rCtx.nonNullInputs.begin(), rCtx.nonNullInputs.end());
  joinCtx.inputTypes.insert(joinCtx.inputTypes.end(),
                            rCtx.inputTypes.begin(), rCtx.inputTypes.end());
  joinCtx.unknownAsFalse = true;

  const auto pushPair = extractPushableJoinPredicates(
      plan.rex, join.rexPredicates, leftNode.outputs.size(), joinCtx);
  const auto newLeft = filterNewPredicates(plan, leftNode, pushPair.first);
  const auto newRight = filterNewPredicates(plan, rightNode, pushPair.second);
  if (newLeft.empty() && newRight.empty())
    return id;

  auto wrapFilter = [&](RelId childId, std::vector<RexId> preds) -> RelId {
    const RelNode &child = plan.nodes.at(childId);
    if (child.kind == RelKind::Filter) {
      RelNode merged = child;
      merged.rexPredicates.insert(merged.rexPredicates.end(), preds.begin(), preds.end());
      return append(std::move(merged));
    }
    RelNode filter;
    filter.kind = RelKind::Filter;
    filter.query = join.query;
    filter.origin = join.origin;
    filter.inputs = {childId};
    filter.outputs = child.outputs;
    filter.rexPredicates = std::move(preds);
    return append(std::move(filter));
  };

  RelNode updated = join;
  if (!newLeft.empty())
    updated.inputs[0] = wrapFilter(join.inputs[0], newLeft);
  if (!newRight.empty())
    updated.inputs[1] = wrapFilter(join.inputs[1], newRight);
  return append(std::move(updated));
}

} // namespace quesail::sql::optimizer::detail
