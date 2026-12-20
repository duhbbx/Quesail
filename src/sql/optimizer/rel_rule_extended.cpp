#include "quesail/sql/optimizer/rel_rule.hpp"
#include "quesail/sql/optimizer/rex_ir_helpers.hpp"
#include <algorithm>
#include <cmath>
#include <vector>

namespace quesail::sql::optimizer {
namespace {

bool sameCol(const ColumnRef &a, const ColumnRef &b) {
  return a.query == b.query && a.table == b.table && a.name == b.name;
}

bool sameShape(const std::vector<ColumnRef> &a, const std::vector<ColumnRef> &b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), sameCol);
}

bool isEmptyValues(const RelNode &n) {
  return n.kind == RelKind::Values && n.valueCount == 0;
}

bool isSingleRowValues(const RelNode &n) {
  return n.kind == RelKind::Values && n.valueCount <= 1;
}

bool isLiteralBound(const std::optional<double> &x) {
  return x && std::isfinite(*x) && *x >= 0 && *x <= 9007199254740991. && std::floor(*x) == *x;
}

RelId appendNode(RelRuleContext &ctx, RelNode node) {
  if (ctx.appendNode)
    return ctx.appendNode(std::move(node));
  if (ctx.plan.nodes.size() >= ctx.maxNodes)
    return 0;
  ctx.plan.nodes.push_back(std::move(node));
  return static_cast<RelId>(ctx.plan.nodes.size() - 1);
}

RelNode makeEmptyValuesLike(const RelNode &src) {
  RelNode empty;
  empty.kind = RelKind::Values;
  empty.query = src.query;
  empty.origin = src.origin;
  empty.outputs = src.outputs;
  empty.valueTypes = src.valueTypes;
  empty.valueCount = 0;
  return empty;
}

bool allMovableRex(const RexArena &arena, const std::vector<RexId> &preds) {
  if (preds.empty())
    return false;
  for (const RexId rid : preds) {
    if (!rid || rid >= arena.nodes.size() || !rexIsMovable(arena, rid))
      return false;
  }
  return true;
}

bool hasSamePreds(const RexArena &arena, const std::vector<RexId> &a,
                  const std::vector<RexId> &b) {
  if (a.size() != b.size())
    return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (a[i] != b[i] && !arena.structurallyEqual(a[i], b[i]))
      return false;
  }
  return true;
}

RexId shiftInputRefs(RexArena &arena, RexId id, std::size_t subtract,
                     std::size_t depth = 0) {
  if (!id || id >= arena.nodes.size() || depth > 48)
    return 0;
  const RexNode orig = arena.get(id);
  if (orig.kind == RexKind::InputRef) {
    if (orig.inputOrdinal < subtract)
      return 0;
    RexNode shifted = orig;
    shifted.inputOrdinal -= subtract;
    return arena.intern(std::move(shifted));
  }
  if (orig.kind == RexKind::ModelRef)
    return 0;
  if (orig.args.empty())
    return id;
  std::vector<RexId> nextArgs;
  nextArgs.reserve(orig.args.size());
  bool changed = false;
  for (const RexId arg : orig.args) {
    const RexId mapped = shiftInputRefs(arena, arg, subtract, depth + 1);
    if (!mapped)
      return 0;
    if (mapped != arg)
      changed = true;
    nextArgs.push_back(mapped);
  }
  if (!changed)
    return id;
  RexNode copy = orig;
  copy.args = std::move(nextArgs);
  return arena.intern(std::move(copy));
}

bool isIdentityRexProjection(const RexArena &arena, const std::vector<RexId> &rexKeys,
                             std::size_t expectedSize) {
  if (rexKeys.size() != expectedSize)
    return false;
  for (std::size_t i = 0; i < rexKeys.size(); ++i) {
    const RexId rid = rexKeys[i];
    if (!rid || rid >= arena.nodes.size())
      return false;
    const auto &rn = arena.get(rid);
    if (rn.kind != RexKind::InputRef || rn.inputOrdinal != i)
      return false;
  }
  return true;
}

RelId wrapFilter(RelRuleContext &ctx, const RelNode &templateFilter, RelId childId,
                 std::vector<RexId> preds) {
  if (preds.empty())
    return childId;
  const RelNode child = ctx.plan.nodes[childId];
  if (child.kind == RelKind::Filter) {
    RelNode merged = child;
    for (const RexId p : preds) {
      const bool dup = std::any_of(
          merged.rexPredicates.begin(), merged.rexPredicates.end(),
          [&](RexId existing) {
            return existing == p || ctx.plan.rex.structurallyEqual(existing, p);
          });
      if (!dup)
        merged.rexPredicates.push_back(p);
    }
    if (merged.rexPredicates.size() == child.rexPredicates.size())
      return childId;
    return appendNode(ctx, std::move(merged));
  }
  RelNode flt = templateFilter;
  flt.inputs = {childId};
  flt.outputs = child.outputs;
  flt.rexPredicates = std::move(preds);
  return appendNode(ctx, std::move(flt));
}

} // namespace

void registerExtendedDeclarativeRules(RelRuleRegistry &registry) {
  // 13. DeclarativeFilterPushThroughProject: Filter(Project(X)) -> Project(Filter'(X))
  registry.registerRule({
      "DeclarativeFilterPushThroughProject",
      "predicate",
      "Push pure-Rex filter predicates through a movable projection by remapping InputRefs",
      RelPattern::op(RelKind::Filter,
                     {RelPattern::op(RelKind::Project, {RelPattern::any()}, true)}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &flt = p.nodes[id];
            const auto &proj = p.nodes[flt.inputs[0]];
            if (proj.distinct || proj.rexKeys.empty() ||
                proj.rexKeys.size() != proj.outputs.size() ||
                !sameShape(flt.outputs, proj.outputs))
              return false;
            return allMovableRex(p.rex, flt.rexPredicates) &&
                   allMovableRex(p.rex, proj.rexKeys);
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        const auto flt = ctx.plan.nodes[m.captures[0]];
        const auto proj = ctx.plan.nodes[m.captures[1]];
        std::vector<RexId> remapped;
        remapped.reserve(flt.rexPredicates.size());
        for (const RexId pred : flt.rexPredicates) {
          const RexId mapped = rexRemapInputRefs(ctx.plan.rex, pred, proj.rexKeys);
          if (!mapped)
            return m.root;
          remapped.push_back(mapped);
        }
        const RelId newFilter = wrapFilter(ctx, flt, proj.inputs[0], std::move(remapped));
        if (!newFilter)
          return m.root;
        RelNode newProj = proj;
        newProj.inputs = {newFilter};
        return appendNode(ctx, std::move(newProj));
      },
  });

  // 14. DeclarativeFilterPushThroughAggregate: push predicates over grouping keys below Aggregate
  registry.registerRule({
      "DeclarativeFilterPushThroughAggregate",
      "predicate",
      "Push pure-Rex filter predicates that reference only grouping keys below Aggregate",
      RelPattern::op(RelKind::Filter,
                     {RelPattern::op(RelKind::Aggregate, {RelPattern::any()}, true)}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &flt = p.nodes[id];
            const auto &agg = p.nodes[flt.inputs[0]];
            if (!agg.rexGroupingSets.empty() || agg.rexKeys.empty() ||
                !sameShape(flt.outputs, agg.outputs))
              return false;
            return allMovableRex(p.rex, flt.rexPredicates) &&
                   allMovableRex(p.rex, agg.rexKeys);
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        const auto flt = ctx.plan.nodes[m.captures[0]];
        const auto agg = ctx.plan.nodes[m.captures[1]];
        const auto &aggInput = ctx.plan.nodes[agg.inputs[0]];
        const bool sameAsInput = sameShape(agg.outputs, aggInput.outputs);
        std::vector<RexId> pushable;
        std::vector<RexId> residual;
        for (const RexId pred : flt.rexPredicates) {
          std::vector<std::size_t> ords;
          const bool okOrds = rexCollectInputOrdinals(ctx.plan.rex, pred, ords);
          if (!okOrds) {
            residual.push_back(pred);
            continue;
          }
          if (sameAsInput) {
            // Quesail logical.cpp keeps input ordinals on Aggregate::outputs;
            // only predicates whose ordinals are exact grouping key InputRefs are safe.
            const bool allGroupKeyInputRefs = std::all_of(
                ords.begin(), ords.end(), [&](std::size_t ord) {
                  return std::any_of(agg.rexKeys.begin(), agg.rexKeys.end(), [&](RexId k) {
                    if (!k || k >= ctx.plan.rex.nodes.size())
                      return false;
                    const auto &kn = ctx.plan.rex.get(k);
                    return kn.kind == RexKind::InputRef && kn.inputOrdinal == ord;
                  });
                });
            if (allGroupKeyInputRefs) {
              pushable.push_back(pred);
              continue;
            }
          } else {
            const bool onlyLeadingGroupKeys = std::all_of(
                ords.begin(), ords.end(), [&](std::size_t ord) {
                  return ord < agg.rexKeys.size();
                });
            if (onlyLeadingGroupKeys) {
              const RexId mapped = rexRemapInputRefs(ctx.plan.rex, pred, agg.rexKeys);
              if (mapped) {
                pushable.push_back(mapped);
                continue;
              }
            }
          }
          residual.push_back(pred);
        }
        if (pushable.empty())
          return m.root;
        const RelId newFilter = wrapFilter(ctx, flt, agg.inputs[0], std::move(pushable));
        if (!newFilter)
          return m.root;
        RelNode newAgg = agg;
        newAgg.inputs = {newFilter};
        const RelId newAggId = appendNode(ctx, std::move(newAgg));
        if (!newAggId)
          return m.root;
        if (residual.empty())
          return newAggId;
        RelNode topFilter = flt;
        topFilter.inputs = {newAggId};
        topFilter.rexPredicates = std::move(residual);
        return appendNode(ctx, std::move(topFilter));
      },
  });

  // 15. DeclarativeFilterPushThroughSetOp: Filter(SetOperation(A, B, ...)) -> SetOp(Filter(A), ...)
  registry.registerRule({
      "DeclarativeFilterPushThroughSetOp",
      "predicate",
      "Push pure-Rex filter predicates into every branch of a SetOperation",
      RelPattern::op(RelKind::Filter,
                     {RelPattern::op(RelKind::SetOperation)}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &flt = p.nodes[id];
            const auto &setOp = p.nodes[flt.inputs[0]];
            if (setOp.inputs.size() < 2 || setOp.setAlgorithm != SetAlgorithm::Native ||
                !allMovableRex(p.rex, flt.rexPredicates))
              return false;
            const std::size_t width = setOp.outputs.size();
            if (width == 0 || flt.outputs.size() != width)
              return false;
            for (const RelId branchId : setOp.inputs) {
              if (!branchId || branchId >= p.nodes.size() ||
                  p.nodes[branchId].outputs.size() != width)
                return false;
            }
            for (const RexId pred : flt.rexPredicates) {
              std::vector<std::size_t> ords;
              if (!rexCollectInputOrdinals(p.rex, pred, ords))
                return false;
              for (const std::size_t ord : ords) {
                if (ord >= width)
                  return false;
              }
            }
            return true;
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        const auto flt = ctx.plan.nodes[m.captures[0]];
        RelNode setOp = ctx.plan.nodes[m.captures[1]];
        bool anyChanged = false;
        for (RelId &branchId : setOp.inputs) {
          const RelId wrapped = wrapFilter(ctx, flt, branchId, flt.rexPredicates);
          if (!wrapped)
            return m.root;
          if (wrapped != branchId) {
            branchId = wrapped;
            anyChanged = true;
          }
        }
        if (!anyChanged)
          return m.root;
        return appendNode(ctx, std::move(setOp));
      },
  });

  // 16. DeclarativeFilterPushThroughWindow: push constant or window-independent predicates below Window
  registry.registerRule({
      "DeclarativeFilterPushThroughWindow",
      "predicate",
      "Push constant or pass-through pure-Rex filter predicates below Window without altering window frames",
      RelPattern::op(RelKind::Filter,
                     {RelPattern::op(RelKind::Window, {RelPattern::any()}, true)}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &flt = p.nodes[id];
            const auto &win = p.nodes[flt.inputs[0]];
            return sameShape(flt.outputs, win.outputs) &&
                   allMovableRex(p.rex, flt.rexPredicates);
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        const auto flt = ctx.plan.nodes[m.captures[0]];
        const auto win = ctx.plan.nodes[m.captures[1]];
        const bool noWindows = win.windowGroups.empty() &&
                               sameShape(win.outputs, ctx.plan.nodes[win.inputs[0]].outputs);
        std::vector<RexId> pushable;
        std::vector<RexId> residual;
        for (const RexId pred : flt.rexPredicates) {
          std::vector<std::size_t> ords;
          const bool okOrds = rexCollectInputOrdinals(ctx.plan.rex, pred, ords);
          if (noWindows || (okOrds && ords.empty())) {
            pushable.push_back(pred);
          } else {
            residual.push_back(pred);
          }
        }
        if (pushable.empty())
          return m.root;
        const RelId newFilter = wrapFilter(ctx, flt, win.inputs[0], std::move(pushable));
        if (!newFilter)
          return m.root;
        RelNode newWin = win;
        newWin.inputs = {newFilter};
        const RelId newWinId = appendNode(ctx, std::move(newWin));
        if (!newWinId)
          return m.root;
        if (residual.empty())
          return newWinId;
        RelNode topFilter = flt;
        topFilter.inputs = {newWinId};
        topFilter.rexPredicates = std::move(residual);
        return appendNode(ctx, std::move(topFilter));
      },
  });

  // 17. DeclarativeFilterPushThroughSort: Filter(Sort(X)) -> Sort(Filter(X))
  registry.registerRule({
      "DeclarativeFilterPushThroughSort",
      "predicate",
      "Push pure-Rex filter below Sort because filtering preserves relative row ordering",
      RelPattern::op(RelKind::Filter,
                     {RelPattern::op(RelKind::Sort, {RelPattern::any()}, true)}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &flt = p.nodes[id];
            const auto &sort = p.nodes[flt.inputs[0]];
            return sameShape(flt.outputs, sort.outputs) &&
                   allMovableRex(p.rex, flt.rexPredicates);
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        const auto flt = ctx.plan.nodes[m.captures[0]];
        const auto sort = ctx.plan.nodes[m.captures[1]];
        const RelId newFilter = wrapFilter(ctx, flt, sort.inputs[0], flt.rexPredicates);
        if (!newFilter)
          return m.root;
        RelNode newSort = sort;
        newSort.inputs = {newFilter};
        return appendNode(ctx, std::move(newSort));
      },
  });

  // 18. DeclarativeFilterSplitJoin: split pure-Rex Filter above INNER Join into left/right/residual
  registry.registerRule({
      "DeclarativeFilterSplitJoin",
      "join",
      "Split single-side pure-Rex predicates above an Inner Join onto the left and right join inputs",
      RelPattern::op(RelKind::Filter,
                     {RelPattern::op(RelKind::Join, {RelPattern::any(), RelPattern::any()}, true)},
                     true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &flt = p.nodes[id];
            const auto &join = p.nodes[flt.inputs[0]];
            return join.join == compiler::JoinKind::Inner && !join.correlated && !join.scalar &&
                   !join.distinct && !join.fixedOrder &&
                   sameShape(flt.outputs, join.outputs) &&
                   !flt.rexPredicates.empty();
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        const auto flt = ctx.plan.nodes[m.captures[0]];
        RelNode join = ctx.plan.nodes[m.captures[1]];
        const std::size_t leftWidth = ctx.plan.nodes[join.inputs[0]].outputs.size();
        const std::size_t rightWidth = ctx.plan.nodes[join.inputs[1]].outputs.size();
        std::vector<RexId> leftPreds;
        std::vector<RexId> rightPreds;
        std::vector<RexId> residual;

        for (const RexId pred : flt.rexPredicates) {
          std::vector<RexId> conjuncts;
          if (!rexFlattenConjuncts(ctx.plan.rex, pred, conjuncts)) {
            residual.push_back(pred);
            continue;
          }
          for (const RexId term : conjuncts) {
            if (!term || !rexIsMovable(ctx.plan.rex, term)) {
              residual.push_back(term);
              continue;
            }
            std::vector<std::size_t> ords;
            if (!rexCollectInputOrdinals(ctx.plan.rex, term, ords) || ords.empty()) {
              residual.push_back(term);
              continue;
            }
            const bool allLeft = std::all_of(ords.begin(), ords.end(),
                                             [&](std::size_t o) { return o < leftWidth; });
            const bool allRight = std::all_of(ords.begin(), ords.end(), [&](std::size_t o) {
              return o >= leftWidth && o < leftWidth + rightWidth;
            });
            if (allLeft) {
              leftPreds.push_back(term);
            } else if (allRight) {
              const RexId shifted = shiftInputRefs(ctx.plan.rex, term, leftWidth);
              if (shifted)
                rightPreds.push_back(shifted);
              else
                residual.push_back(term);
            } else {
              residual.push_back(term);
            }
          }
        }
        if (leftPreds.empty() && rightPreds.empty())
          return m.root;
        if (!leftPreds.empty()) {
          const RelId nl = wrapFilter(ctx, flt, join.inputs[0], std::move(leftPreds));
          if (!nl)
            return m.root;
          join.inputs[0] = nl;
        }
        if (!rightPreds.empty()) {
          const RelId nr = wrapFilter(ctx, flt, join.inputs[1], std::move(rightPreds));
          if (!nr)
            return m.root;
          join.inputs[1] = nr;
        }
        const RelId newJoin = appendNode(ctx, std::move(join));
        if (!newJoin)
          return m.root;
        if (residual.empty())
          return newJoin;
        RelNode topFilter = flt;
        topFilter.inputs = {newJoin};
        topFilter.rexPredicates = std::move(residual);
        return appendNode(ctx, std::move(topFilter));
      },
  });

  // 19. DeclarativeSortLimitMerge: fold Limit(Sort(X)) ordering keys into Limit when Limit has none
  registry.registerRule({
      "DeclarativeSortLimitMerge",
      "sort",
      "Fuse an adjacent pure-Rex Sort into a literal Limit node to enable Top-N execution",
      RelPattern::op(RelKind::Limit,
                     {RelPattern::op(RelKind::Sort, {RelPattern::any()}, true)}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &lim = p.nodes[id];
            const auto &sort = p.nodes[lim.inputs[0]];
            return !lim.withTies && isLiteralBound(lim.rowLimit) &&
                   isLiteralBound(lim.rowOffset) && lim.rexKeys.empty() &&
                   !sort.rexKeys.empty() &&
                   sort.descending.size() == sort.rexKeys.size() &&
                   sort.nullOrdering.size() == sort.rexKeys.size() &&
                   sameShape(lim.outputs, sort.outputs);
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        const auto &lim = ctx.plan.nodes[m.captures[0]];
        const auto &sort = ctx.plan.nodes[m.captures[1]];
        RelNode fused = lim;
        fused.inputs = sort.inputs;
        fused.rexKeys = sort.rexKeys;
        fused.descending = sort.descending;
        fused.nullOrdering = sort.nullOrdering;
        return appendNode(ctx, std::move(fused));
      },
  });

  // 20. DeclarativeSortPushThroughUnion: push Top-N Limit+Sort into each branch of UNION ALL
  registry.registerRule({
      "DeclarativeSortPushThroughUnion",
      "sort",
      "Push a bounded Top-N ordering into each UNION ALL branch to reduce rows sorted at the root",
      RelPattern::op(RelKind::Limit,
                     {RelPattern::op(RelKind::SetOperation)}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &lim = p.nodes[id];
            const auto &setOp = p.nodes[lim.inputs[0]];
            if (lim.withTies || !isLiteralBound(lim.rowLimit) || !isLiteralBound(lim.rowOffset) ||
                lim.rexKeys.empty() || setOp.setKind != compiler::SetKind::Union ||
                setOp.distinct || setOp.setAlgorithm != SetAlgorithm::Native ||
                setOp.inputs.size() < 2)
              return false;
            const double cap = *lim.rowLimit + *lim.rowOffset;
            if (cap > 9007199254740991.)
              return false;
            for (const RelId branchId : setOp.inputs) {
              if (!branchId || branchId >= p.nodes.size())
                return false;
              const auto &br = p.nodes[branchId];
              if (br.outputs.size() != lim.outputs.size())
                return false;
              if (br.kind == RelKind::Limit && isLiteralBound(br.rowLimit) &&
                  *br.rowLimit <= cap && br.rowOffset.value_or(0.) == 0. &&
                  hasSamePreds(p.rex, br.rexKeys, lim.rexKeys) &&
                  br.descending == lim.descending && br.nullOrdering == lim.nullOrdering) {
                return false; // Already pushed.
              }
            }
            return true;
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        const auto lim = ctx.plan.nodes[m.captures[0]];
        RelNode setOp = ctx.plan.nodes[m.captures[1]];
        const double cap = *lim.rowLimit + *lim.rowOffset;
        for (RelId &branchId : setOp.inputs) {
          const RelNode br = ctx.plan.nodes[branchId];
          RelNode branchLim;
          branchLim.kind = RelKind::Limit;
          branchLim.query = lim.query;
          branchLim.origin = lim.origin;
          branchLim.inputs = {branchId};
          branchLim.outputs = br.outputs;
          branchLim.rexKeys = lim.rexKeys;
          branchLim.descending = lim.descending;
          branchLim.nullOrdering = lim.nullOrdering;
          branchLim.rowLimit = cap;
          branchLim.rowOffset = 0.;
          const RelId pushed = appendNode(ctx, std::move(branchLim));
          if (!pushed)
            return m.root;
          branchId = pushed;
        }
        const RelId newSetOp = appendNode(ctx, std::move(setOp));
        if (!newSetOp)
          return m.root;
        RelNode topLim = lim;
        topLim.inputs = {newSetOp};
        return appendNode(ctx, std::move(topLim));
      },
  });

  // 21. DeclarativeDistinctRemoveOverUnique: drop DISTINCT over <= 1 row input
  registry.registerRule({
      "DeclarativeDistinctRemoveOverUnique",
      "distinct",
      "Remove redundant DISTINCT flag when the input produces at most one row",
      RelPattern::op(RelKind::Project, {RelPattern::any()}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &proj = p.nodes[id];
            if (!proj.distinct)
              return false;
            const auto &child = p.nodes[proj.inputs[0]];
            if (isSingleRowValues(child))
              return true;
            if (child.kind == RelKind::Limit && child.rowLimit && *child.rowLimit <= 1. &&
                !child.withTies)
              return true;
            if (child.kind == RelKind::Aggregate && child.rexKeys.empty() &&
                child.rexGroupingSets.empty())
              return true;
            return false;
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        RelNode proj = ctx.plan.nodes[m.captures[0]];
        proj.distinct = false;
        return appendNode(ctx, std::move(proj));
      },
  });

  // 22. DeclarativePruneEmptyJoin: simplify Joins with empty Values inputs
  registry.registerRule({
      "DeclarativePruneEmptyJoin",
      "empty",
      "Prune or simplify a Join when one or both inputs are empty Values relations",
      RelPattern::op(RelKind::Join, {RelPattern::any(), RelPattern::any()}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &join = p.nodes[id];
            if (join.correlated || join.scalar)
              return false;
            const bool emptyL = isEmptyValues(p.nodes[join.inputs[0]]);
            const bool emptyR = isEmptyValues(p.nodes[join.inputs[1]]);
            if (!emptyL && !emptyR)
              return false;
            using compiler::JoinKind;
            switch (join.join) {
            case JoinKind::Inner:
            case JoinKind::Cross:
              return true;
            case JoinKind::Left:
              return emptyL;
            case JoinKind::Right:
              return emptyR;
            case JoinKind::Full:
              return emptyL && emptyR;
            case JoinKind::First:
              return false;
            }
            return false;
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        return appendNode(ctx, makeEmptyValuesLike(ctx.plan.nodes[m.captures[0]]));
      },
  });

  // 23. DeclarativePruneEmptyFilter: Filter(Values(empty)) -> Values(empty)
  registry.registerRule({
      "DeclarativePruneEmptyFilter",
      "empty",
      "Collapse Filter over an empty Values relation to empty Values",
      RelPattern::op(RelKind::Filter,
                     {RelPattern::op(RelKind::Values).where([](const LogicalPlan &p, RelId id) {
                       return isEmptyValues(p.nodes[id]);
                     })},
                     true),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        return appendNode(ctx, makeEmptyValuesLike(ctx.plan.nodes[m.captures[0]]));
      },
  });

  // 24. DeclarativePruneEmptyProject: Project(Values(empty)) -> Values(empty)
  registry.registerRule({
      "DeclarativePruneEmptyProject",
      "empty",
      "Collapse Project over an empty Values relation to empty Values with projected outputs",
      RelPattern::op(RelKind::Project,
                     {RelPattern::op(RelKind::Values).where([](const LogicalPlan &p, RelId id) {
                       return isEmptyValues(p.nodes[id]);
                     })},
                     true),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        return appendNode(ctx, makeEmptyValuesLike(ctx.plan.nodes[m.captures[0]]));
      },
  });

  // 25. DeclarativePruneEmptySort: Sort(Values(<= 1 row)) -> child
  registry.registerRule({
      "DeclarativePruneEmptySort",
      "empty",
      "Eliminate Sort over a Values relation with zero or one rows",
      RelPattern::op(RelKind::Sort,
                     {RelPattern::op(RelKind::Values).where([](const LogicalPlan &p, RelId id) {
                       return isSingleRowValues(p.nodes[id]);
                     })},
                     true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &sort = p.nodes[id];
            return sameShape(sort.outputs, p.nodes[sort.inputs[0]].outputs);
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        return ctx.plan.nodes[m.captures[0]].inputs[0];
      },
  });

  // 26. DeclarativeAggregateRemoveRedundant: collapse identical stacked group-key-only Aggregates
  registry.registerRule({
      "DeclarativeAggregateRemoveRedundant",
      "aggregate",
      "Remove a redundant outer Aggregate with identical pure-Rex grouping keys and no grouping sets",
      RelPattern::op(RelKind::Aggregate,
                     {RelPattern::op(RelKind::Aggregate, {RelPattern::any()}, true)}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &outer = p.nodes[id];
            const auto &inner = p.nodes[outer.inputs[0]];
            if (!outer.rexGroupingSets.empty() || !inner.rexGroupingSets.empty() ||
                outer.rexKeys.empty() || outer.rexKeys.size() != inner.rexKeys.size() ||
                outer.outputs.size() != outer.rexKeys.size() ||
                !sameShape(outer.outputs, inner.outputs))
              return false;
            return hasSamePreds(p.rex, outer.rexKeys, inner.rexKeys) ||
                   isIdentityRexProjection(p.rex, outer.rexKeys, inner.rexKeys.size());
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        return ctx.plan.nodes[m.captures[0]].inputs[0];
      },
  });

  // 27. DeclarativePruneEmptyLimit: Limit(0, X) or Limit(Values(empty)) -> Values(empty)
  registry.registerRule({
      "DeclarativePruneEmptyLimit",
      "empty",
      "Collapse Limit(0) or Limit over empty Values to an empty Values relation",
      RelPattern::op(RelKind::Limit, {RelPattern::any()}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &lim = p.nodes[id];
            const auto &child = p.nodes[lim.inputs[0]];
            const bool zeroLimit = !lim.withTies && lim.rowLimit && *lim.rowLimit == 0.;
            return zeroLimit || isEmptyValues(child);
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        return appendNode(ctx, makeEmptyValuesLike(ctx.plan.nodes[m.captures[0]]));
      },
  });

  // 28. DeclarativeFilterDropContradiction: Filter with constant FALSE/UNKNOWN -> Values(empty)
  registry.registerRule({
      "DeclarativeFilterDropContradiction",
      "empty",
      "Prune a Filter whose pure-Rex predicate evaluates to constant FALSE or UNKNOWN to empty Values",
      RelPattern::op(RelKind::Filter, {RelPattern::any()}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &flt = p.nodes[id];
            if (flt.rexPredicates.empty())
              return false;
            RexSimplifyContext sctx;
            sctx.unknownAsFalse = true;
            sctx.dialect = {p.program.sourceDialect, p.program.sourceExtension};
            for (const RexId rid : flt.rexPredicates) {
              const auto truth = rexEvaluateConstantTruth(p.rex, rid, sctx);
              if (truth && *truth == 0)
                return true;
            }
            return false;
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        return appendNode(ctx, makeEmptyValuesLike(ctx.plan.nodes[m.captures[0]]));
      },
  });

  // 29. DeclarativeUnionEmptyElimination: drop empty Values branches from UNION [ALL|DISTINCT]
  registry.registerRule({
      "DeclarativeUnionEmptyElimination",
      "empty",
      "Drop empty Values branches from a UNION operator, collapsing single-branch UNION ALL or all-empty UNION",
      RelPattern::op(RelKind::SetOperation)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &setOp = p.nodes[id];
            if (setOp.setKind != compiler::SetKind::Union ||
                setOp.setAlgorithm != SetAlgorithm::Native || setOp.inputs.size() < 2)
              return false;
            std::size_t emptyCount = 0;
            for (const RelId br : setOp.inputs) {
              if (!br || br >= p.nodes.size())
                return false;
              if (isEmptyValues(p.nodes[br]))
                ++emptyCount;
            }
            if (emptyCount == 0)
              return false;
            const std::size_t nonEmpty = setOp.inputs.size() - emptyCount;
            if (nonEmpty == 0)
              return true;
            if (!setOp.distinct) {
              return nonEmpty >= 2 ||
                     sameShape(p.nodes[id].outputs,
                               p.nodes[*std::find_if(setOp.inputs.begin(), setOp.inputs.end(),
                                                     [&](RelId br) {
                                                       return !isEmptyValues(p.nodes[br]);
                                                     })].outputs);
            }
            return nonEmpty >= 2;
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        RelNode setOp = ctx.plan.nodes[m.captures[0]];
        std::vector<RelId> kept;
        kept.reserve(setOp.inputs.size());
        for (const RelId br : setOp.inputs) {
          if (!isEmptyValues(ctx.plan.nodes[br]))
            kept.push_back(br);
        }
        if (kept.empty())
          return appendNode(ctx, makeEmptyValuesLike(setOp));
        if (kept.size() == 1 && !setOp.distinct &&
            sameShape(setOp.outputs, ctx.plan.nodes[kept.front()].outputs)) {
          return kept.front();
        }
        if (kept.size() < 2)
          return m.root;
        setOp.inputs = std::move(kept);
        return appendNode(ctx, std::move(setOp));
      },
  });

  // 30. DeclarativeIntersectEmptyElimination: INTERSECT with any empty branch -> Values(empty)
  registry.registerRule({
      "DeclarativeIntersectEmptyElimination",
      "empty",
      "Collapse an INTERSECT operator to empty Values when any branch is empty",
      RelPattern::op(RelKind::SetOperation)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &setOp = p.nodes[id];
            if (setOp.setKind != compiler::SetKind::Intersect ||
                setOp.setAlgorithm != SetAlgorithm::Native || setOp.inputs.size() < 2)
              return false;
            return std::any_of(setOp.inputs.begin(), setOp.inputs.end(), [&](RelId br) {
              return br && br < p.nodes.size() && isEmptyValues(p.nodes[br]);
            });
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        return appendNode(ctx, makeEmptyValuesLike(ctx.plan.nodes[m.captures[0]]));
      },
  });

  // 31. DeclarativeExceptEmptyElimination: simplify EXCEPT with empty left or right branches
  registry.registerRule({
      "DeclarativeExceptEmptyElimination",
      "empty",
      "Collapse EXCEPT with empty left branch to empty Values or drop empty right-hand branches",
      RelPattern::op(RelKind::SetOperation)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &setOp = p.nodes[id];
            if (setOp.setKind != compiler::SetKind::Except ||
                setOp.setAlgorithm != SetAlgorithm::Native || setOp.inputs.size() < 2)
              return false;
            if (!setOp.inputs.front() || setOp.inputs.front() >= p.nodes.size())
              return false;
            if (isEmptyValues(p.nodes[setOp.inputs.front()]))
              return true;
            std::size_t emptyRight = 0;
            for (std::size_t i = 1; i < setOp.inputs.size(); ++i) {
              const RelId br = setOp.inputs[i];
              if (!br || br >= p.nodes.size())
                return false;
              if (isEmptyValues(p.nodes[br]))
                ++emptyRight;
            }
            if (emptyRight == 0)
              return false;
            const std::size_t nonEmptyTotal = setOp.inputs.size() - emptyRight;
            return nonEmptyTotal >= 2 ||
                   (!setOp.distinct &&
                    sameShape(setOp.outputs, p.nodes[setOp.inputs.front()].outputs));
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        RelNode setOp = ctx.plan.nodes[m.captures[0]];
        if (isEmptyValues(ctx.plan.nodes[setOp.inputs.front()]))
          return appendNode(ctx, makeEmptyValuesLike(setOp));
        std::vector<RelId> kept{setOp.inputs.front()};
        for (std::size_t i = 1; i < setOp.inputs.size(); ++i) {
          if (!isEmptyValues(ctx.plan.nodes[setOp.inputs[i]]))
            kept.push_back(setOp.inputs[i]);
        }
        if (kept.size() == 1 && !setOp.distinct &&
            sameShape(setOp.outputs, ctx.plan.nodes[kept.front()].outputs)) {
          return kept.front();
        }
        if (kept.size() < 2)
          return m.root;
        setOp.inputs = std::move(kept);
        return appendNode(ctx, std::move(setOp));
      },
  });

  // 32. DeclarativeInnerJoinTrueToCross: Inner Join with all constant-TRUE predicates -> Cross Join
  registry.registerRule({
      "DeclarativeInnerJoinTrueToCross",
      "join",
      "Convert an Inner Join whose pure-Rex predicates all evaluate to constant TRUE into a Cross Join",
      RelPattern::op(RelKind::Join, {RelPattern::any(), RelPattern::any()}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &join = p.nodes[id];
            if (join.join != compiler::JoinKind::Inner || join.rexPredicates.empty() ||
                join.correlated || join.scalar)
              return false;
            RexSimplifyContext sctx;
            sctx.unknownAsFalse = true;
            sctx.dialect = {p.program.sourceDialect, p.program.sourceExtension};
            return std::all_of(join.rexPredicates.begin(), join.rexPredicates.end(),
                               [&](RexId rid) {
                                 const auto truth = rexEvaluateConstantTruth(p.rex, rid, sctx);
                                 return truth && *truth == 1;
                               });
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        RelNode join = ctx.plan.nodes[m.captures[0]];
        join.join = compiler::JoinKind::Cross;
        join.rexPredicates.clear();
        return appendNode(ctx, std::move(join));
      },
  });

  // 33. DeclarativeJoinFalsePrune: Inner/Cross Join with constant FALSE/UNKNOWN -> Values(empty)
  registry.registerRule({
      "DeclarativeJoinFalsePrune",
      "empty",
      "Prune an Inner or Cross Join with a constant FALSE/UNKNOWN predicate to empty Values",
      RelPattern::op(RelKind::Join, {RelPattern::any(), RelPattern::any()}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &join = p.nodes[id];
            if ((join.join != compiler::JoinKind::Inner &&
                 join.join != compiler::JoinKind::Cross) ||
                join.rexPredicates.empty() || join.correlated || join.scalar)
              return false;
            RexSimplifyContext sctx;
            sctx.unknownAsFalse = true;
            sctx.dialect = {p.program.sourceDialect, p.program.sourceExtension};
            return std::any_of(join.rexPredicates.begin(), join.rexPredicates.end(),
                               [&](RexId rid) {
                                 const auto truth = rexEvaluateConstantTruth(p.rex, rid, sctx);
                                 return truth && *truth == 0;
                               });
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        return appendNode(ctx, makeEmptyValuesLike(ctx.plan.nodes[m.captures[0]]));
      },
  });

  // 34. DeclarativeSemiAntiJoinEmptyPrune: simplify SemiJoin/AntiJoin over empty inputs
  registry.registerRule({
      "DeclarativeSemiAntiJoinEmptyPrune",
      "empty",
      "Simplify SemiJoin/AntiJoin when either input is an empty Values relation",
      RelPattern::any()
          .where([](const LogicalPlan &p, RelId id) {
            const auto &n = p.nodes[id];
            if ((n.kind != RelKind::SemiJoin && n.kind != RelKind::AntiJoin) ||
                n.inputs.size() != 2)
              return false;
            const bool emptyL = isEmptyValues(p.nodes[n.inputs[0]]);
            const bool emptyR = isEmptyValues(p.nodes[n.inputs[1]]);
            if (emptyL)
              return true;
            if (!emptyR)
              return false;
            return n.kind == RelKind::SemiJoin ||
                   sameShape(n.outputs, p.nodes[n.inputs[0]].outputs);
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        const auto &n = ctx.plan.nodes[m.captures[0]];
        if (isEmptyValues(ctx.plan.nodes[n.inputs[0]]) || n.kind == RelKind::SemiJoin)
          return appendNode(ctx, makeEmptyValuesLike(n));
        return n.inputs[0];
      },
  });

  // 35. DeclarativeSortOverLimitZeroElimination: Sort(Limit(0, X)) -> Values(empty)
  registry.registerRule({
      "DeclarativeSortOverLimitZeroElimination",
      "empty",
      "Collapse Sort over a Limit(0) node directly to an empty Values relation",
      RelPattern::op(RelKind::Sort,
                     {RelPattern::op(RelKind::Limit, {RelPattern::any()}, true).where(
                         [](const LogicalPlan &p, RelId id) {
                           const auto &lim = p.nodes[id];
                           return !lim.withTies && lim.rowLimit && *lim.rowLimit == 0.;
                         })},
                     true),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        return appendNode(ctx, makeEmptyValuesLike(ctx.plan.nodes[m.captures[0]]));
      },
  });

  // 36. DeclarativeAggregateGroupedEmptyPrune: grouped Aggregate(Values(empty)) -> Values(empty)
  registry.registerRule({
      "DeclarativeAggregateGroupedEmptyPrune",
      "empty",
      "Collapse a grouped Aggregate (with non-empty grouping keys and no grouping sets) over empty Values",
      RelPattern::op(RelKind::Aggregate,
                     {RelPattern::op(RelKind::Values).where([](const LogicalPlan &p, RelId id) {
                       return isEmptyValues(p.nodes[id]);
                     })},
                     true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &agg = p.nodes[id];
            return !agg.rexKeys.empty() && agg.rexGroupingSets.empty();
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        return appendNode(ctx, makeEmptyValuesLike(ctx.plan.nodes[m.captures[0]]));
      },
  });

  // 37. DeclarativeWindowOverEmptyPrune: Window(Values(empty)) -> Values(empty)
  registry.registerRule({
      "DeclarativeWindowOverEmptyPrune",
      "empty",
      "Collapse a Window operator over an empty Values relation to empty Values",
      RelPattern::op(RelKind::Window,
                     {RelPattern::op(RelKind::Values).where([](const LogicalPlan &p, RelId id) {
                       return isEmptyValues(p.nodes[id]);
                     })},
                     true),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        return appendNode(ctx, makeEmptyValuesLike(ctx.plan.nodes[m.captures[0]]));
      },
  });

  // 38. DeclarativeUnionAllFlatten: flatten nested native UNION ALL into a single N-ary UNION ALL
  registry.registerRule({
      "DeclarativeUnionAllFlatten",
      "setop",
      "Flatten nested native UNION ALL operators with matching output arity into a single N-ary UNION ALL",
      RelPattern::op(RelKind::SetOperation)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &setOp = p.nodes[id];
            if (setOp.setKind != compiler::SetKind::Union || setOp.distinct ||
                setOp.setAlgorithm != SetAlgorithm::Native || setOp.inputs.size() < 2)
              return false;
            std::size_t total = 0;
            bool hasNested = false;
            for (const RelId br : setOp.inputs) {
              if (!br || br >= p.nodes.size())
                return false;
              const auto &child = p.nodes[br];
              if (child.kind == RelKind::SetOperation &&
                  child.setKind == compiler::SetKind::Union && !child.distinct &&
                  child.setAlgorithm == SetAlgorithm::Native && !child.inputs.empty() &&
                  child.outputs.size() == setOp.outputs.size()) {
                hasNested = true;
                total += child.inputs.size();
              } else {
                ++total;
              }
            }
            return hasNested && total <= 64;
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        RelNode setOp = ctx.plan.nodes[m.captures[0]];
        std::vector<RelId> flattened;
        for (const RelId br : setOp.inputs) {
          const auto &child = ctx.plan.nodes[br];
          if (child.kind == RelKind::SetOperation &&
              child.setKind == compiler::SetKind::Union && !child.distinct &&
              child.setAlgorithm == SetAlgorithm::Native && !child.inputs.empty() &&
              child.outputs.size() == setOp.outputs.size()) {
            flattened.insert(flattened.end(), child.inputs.begin(), child.inputs.end());
          } else {
            flattened.push_back(br);
          }
        }
        setOp.inputs = std::move(flattened);
        return appendNode(ctx, std::move(setOp));
      },
  });
}

} // namespace quesail::sql::optimizer
