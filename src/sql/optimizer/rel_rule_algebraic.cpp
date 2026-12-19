#include "quesail/sql/optimizer/rel_rule.hpp"
#include "quesail/sql/optimizer/rex_ir_helpers.hpp"
#include "quesail/sql/optimizer/rex_semantic.hpp"
#include <algorithm>
#include <cmath>
#include <unordered_set>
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

bool isSingletonRel(const RelNode &n) {
  if (n.kind == RelKind::Values && n.valueCount <= 1)
    return true;
  if (n.kind == RelKind::Limit && !n.withTies && n.rowLimit && *n.rowLimit <= 1.0)
    return true;
  if (n.kind == RelKind::Aggregate && n.rexKeys.empty() && n.rexGroupingSets.empty())
    return true;
  return false;
}

bool isFiniteNonNegInt(const std::optional<double> &x) {
  return x && std::isfinite(*x) && *x >= 0.0 && *x <= 9007199254740991.0 &&
         std::floor(*x) == *x;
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

bool allPureAndMovable(const LogicalPlan &plan, const std::vector<RexId> &ids) {
  if (ids.empty())
    return false;
  for (const RexId rid : ids) {
    if (!rid || rid >= plan.rex.nodes.size() || !rexIsMovable(plan.rex, rid) ||
        rexHasSideEffects(plan, rid))
      return false;
  }
  return true;
}

bool allRexKeysEqual(const RexArena &arena, const std::vector<RexId> &a,
                     const std::vector<RexId> &b) {
  if (a.size() != b.size())
    return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (a[i] != b[i] && !arena.structurallyEqual(a[i], b[i]))
      return false;
  }
  return true;
}

bool ordinalsInRange(const RexArena &arena, RexId id, std::size_t width) {
  std::vector<std::size_t> ords;
  if (!rexCollectInputOrdinals(arena, id, ords))
    return false;
  return std::all_of(ords.begin(), ords.end(), [width](std::size_t o) { return o < width; });
}

bool isIdentityKeys(const RexArena &arena, const std::vector<RexId> &keys, std::size_t width) {
  if (keys.size() != width)
    return false;
  for (std::size_t i = 0; i < width; ++i) {
    const RexId rid = keys[i];
    if (!rid || rid >= arena.nodes.size())
      return false;
    const auto &rn = arena.get(rid);
    if (rn.kind != RexKind::InputRef || rn.inputOrdinal != i)
      return false;
  }
  return true;
}

RexId shiftInputRefs(RexArena &arena, RexId id, std::size_t subtract, std::size_t depth = 0) {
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

RexId swapJoinInputRefs(RexArena &arena, RexId id, std::size_t leftWidth,
                        std::size_t rightWidth, std::size_t depth = 0) {
  if (!id || id >= arena.nodes.size() || depth > 48)
    return 0;
  const RexNode orig = arena.get(id);
  if (orig.kind == RexKind::InputRef) {
    if (orig.inputOrdinal >= leftWidth + rightWidth)
      return 0;
    RexNode swapped = orig;
    if (orig.inputOrdinal < leftWidth)
      swapped.inputOrdinal = rightWidth + orig.inputOrdinal;
    else
      swapped.inputOrdinal = orig.inputOrdinal - leftWidth;
    return arena.intern(std::move(swapped));
  }
  if (orig.kind == RexKind::ModelRef)
    return 0;
  if (orig.args.empty())
    return id;
  std::vector<RexId> nextArgs;
  nextArgs.reserve(orig.args.size());
  bool changed = false;
  for (const RexId arg : orig.args) {
    const RexId mapped = swapJoinInputRefs(arena, arg, leftWidth, rightWidth, depth + 1);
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

RelId wrapOrMergeFilter(RelRuleContext &ctx, const RelNode &templateFilter, RelId childId,
                        const std::vector<RexId> &preds) {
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
  flt.rexPredicates = preds;
  return appendNode(ctx, std::move(flt));
}

bool coversKnownPrimaryKey(const LogicalPlan &plan, const RelNode &proj, const RelNode &scan) {
  if (scan.kind != RelKind::Scan || !scan.table || scan.query == 0 ||
      scan.query > plan.program.queries.size())
    return false;
  const auto &q = plan.program.queries[scan.query - 1];
  if (*scan.table >= q.tables.size())
    return false;
  const auto &def = q.tables[*scan.table].definition;
  if (!def || !def->primaryKeyKnown || def->primaryKey.empty())
    return false;
  std::unordered_set<std::string> projectedPkCols;
  for (const RexId rid : proj.rexKeys) {
    if (!rid || rid >= plan.rex.nodes.size())
      continue;
    const auto &rn = plan.rex.get(rid);
    if (rn.kind == RexKind::InputRef && rn.inputOrdinal < scan.outputs.size()) {
      projectedPkCols.insert(scan.outputs[rn.inputOrdinal].name);
    }
  }
  for (const std::string &pkCol : def->primaryKey) {
    if (!projectedPkCols.count(pkCol))
      return false;
  }
  return true;
}

bool isStrictlySmallerBuildCandidate(const RelNode &left, const RelNode &right) {
  if (left.kind == RelKind::Values && right.kind != RelKind::Values)
    return true;
  if (left.kind == RelKind::Values && right.kind == RelKind::Values &&
      left.valueCount < right.valueCount)
    return true;
  if (left.kind == RelKind::Limit && !left.withTies && isFiniteNonNegInt(left.rowLimit)) {
    if (right.kind == RelKind::Values && *left.rowLimit < static_cast<double>(right.valueCount))
      return true;
    if (*left.rowLimit <= 1.0 && right.kind == RelKind::Scan)
      return true;
  }
  return false;
}

} // namespace

void registerAlgebraicDeclarativeRules(RelRuleRegistry &registry) {
  // 29. DeclarativeFilterOverUnionPushdown: push side-effect-free Filter below Union branches
  registry.registerRule({
      "DeclarativeFilterOverUnionPushdown",
      "union",
      "Push side-effect-free pure-Rex filter predicates into every branch of a Union",
      RelPattern::op(RelKind::Filter, {RelPattern::op(RelKind::SetOperation)}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &flt = p.nodes[id];
            const auto &setOp = p.nodes[flt.inputs[0]];
            if (setOp.setKind != compiler::SetKind::Union ||
                setOp.setAlgorithm != SetAlgorithm::Native ||
                setOp.inputs.size() < 2 ||
                !allPureAndMovable(p, flt.rexPredicates))
              return false;
            const std::size_t width = setOp.outputs.size();
            if (width == 0 || flt.outputs.size() != width)
              return false;
            for (const RelId brId : setOp.inputs) {
              if (!brId || brId >= p.nodes.size() || p.nodes[brId].outputs.size() != width)
                return false;
            }
            for (const RexId pred : flt.rexPredicates) {
              if (!ordinalsInRange(p.rex, pred, width))
                return false;
            }
            return true;
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        const auto flt = ctx.plan.nodes[m.captures[0]];
        RelNode setOp = ctx.plan.nodes[m.captures[1]];
        bool changed = false;
        for (RelId &brId : setOp.inputs) {
          const RelId wrapped = wrapOrMergeFilter(ctx, flt, brId, flt.rexPredicates);
          if (!wrapped)
            return m.root;
          if (wrapped != brId) {
            brId = wrapped;
            changed = true;
          }
        }
        if (!changed)
          return m.root;
        setOp.outputs = flt.outputs;
        return appendNode(ctx, std::move(setOp));
      },
  });

  // 30. DeclarativeProjectOverUnionPushdown: push side-effect-free Project into UNION ALL branches
  registry.registerRule({
      "DeclarativeProjectOverUnionPushdown",
      "union",
      "Push a side-effect-free pure-Rex projection into every branch of a UNION ALL",
      RelPattern::op(RelKind::Project, {RelPattern::op(RelKind::SetOperation)}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &proj = p.nodes[id];
            const auto &setOp = p.nodes[proj.inputs[0]];
            if (proj.distinct || setOp.setKind != compiler::SetKind::Union ||
                setOp.distinct || setOp.setAlgorithm != SetAlgorithm::Native ||
                setOp.inputs.size() < 2 ||
                proj.rexKeys.empty() || proj.rexKeys.size() != proj.outputs.size() ||
                !allPureAndMovable(p, proj.rexKeys))
              return false;
            const std::size_t width = setOp.outputs.size();
            if (width == 0)
              return false;
            for (const RelId brId : setOp.inputs) {
              if (!brId || brId >= p.nodes.size() || p.nodes[brId].outputs.size() != width)
                return false;
            }
            for (const RexId rk : proj.rexKeys) {
              if (!ordinalsInRange(p.rex, rk, width))
                return false;
            }
            return true;
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        const auto proj = ctx.plan.nodes[m.captures[0]];
        RelNode setOp = ctx.plan.nodes[m.captures[1]];
        for (RelId &brId : setOp.inputs) {
          RelNode branchProj;
          branchProj.kind = RelKind::Project;
          branchProj.query = ctx.plan.nodes[brId].query;
          branchProj.origin = proj.origin;
          branchProj.inputs = {brId};
          branchProj.outputs = proj.outputs;
          branchProj.rexKeys = proj.rexKeys;
          const RelId pushed = appendNode(ctx, std::move(branchProj));
          if (!pushed)
            return m.root;
          brId = pushed;
        }
        setOp.outputs = proj.outputs;
        return appendNode(ctx, std::move(setOp));
      },
  });

  // 31. DeclarativeLimitOverEmptyFold: fold Limit(0), Limit(empty), or Offset >= Values cardinality
  registry.registerRule({
      "DeclarativeLimitOverEmptyFold",
      "empty",
      "Fold Limit over empty input, LIMIT 0, or OFFSET covering all Values rows into empty Values",
      RelPattern::op(RelKind::Limit, {RelPattern::any()}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &lim = p.nodes[id];
            const auto &child = p.nodes[lim.inputs[0]];
            if (isEmptyValues(child))
              return true;
            if (!lim.withTies && lim.rowLimit && *lim.rowLimit == 0.0)
              return true;
            if (child.kind == RelKind::Values && isFiniteNonNegInt(lim.rowOffset) &&
                *lim.rowOffset >= static_cast<double>(child.valueCount))
              return true;
            return false;
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        return appendNode(ctx, makeEmptyValuesLike(ctx.plan.nodes[m.captures[0]]));
      },
  });

  // 32. DeclarativeFilterOverJoinSplit: split pure side-effect-free Filter above Inner/Cross/Left Join
  registry.registerRule({
      "DeclarativeFilterOverJoinSplit",
      "join",
      "Split side-effect-free conjuncts above a Join onto eligible inputs while preserving residual predicates",
      RelPattern::op(RelKind::Filter,
                     {RelPattern::op(RelKind::Join, {RelPattern::any(), RelPattern::any()}, true)},
                     true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &flt = p.nodes[id];
            const auto &join = p.nodes[flt.inputs[0]];
            const bool supportedKind =
                join.join == compiler::JoinKind::Inner ||
                join.join == compiler::JoinKind::Cross ||
                join.join == compiler::JoinKind::Left;
            return supportedKind && !join.correlated && !join.scalar &&
                   !join.distinct && !join.fixedOrder &&
                   sameShape(flt.outputs, join.outputs) &&
                   !flt.rexPredicates.empty();
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        const auto flt = ctx.plan.nodes[m.captures[0]];
        RelNode join = ctx.plan.nodes[m.captures[1]];
        const std::size_t leftW = ctx.plan.nodes[join.inputs[0]].outputs.size();
        const std::size_t rightW = ctx.plan.nodes[join.inputs[1]].outputs.size();
        const bool canPushRight = join.join != compiler::JoinKind::Left;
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
            if (!term || !rexIsMovable(ctx.plan.rex, term) ||
                rexHasSideEffects(ctx.plan, term)) {
              residual.push_back(term);
              continue;
            }
            std::vector<std::size_t> ords;
            if (!rexCollectInputOrdinals(ctx.plan.rex, term, ords) || ords.empty()) {
              residual.push_back(term);
              continue;
            }
            const bool allLeft = std::all_of(
                ords.begin(), ords.end(), [leftW](std::size_t o) { return o < leftW; });
            const bool allRight = std::all_of(ords.begin(), ords.end(),
                                              [leftW, rightW](std::size_t o) {
                                                return o >= leftW && o < leftW + rightW;
                                              });
            if (allLeft) {
              leftPreds.push_back(term);
            } else if (canPushRight && allRight) {
              const RexId shifted = shiftInputRefs(ctx.plan.rex, term, leftW);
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
          const RelId nl = wrapOrMergeFilter(ctx, flt, join.inputs[0], leftPreds);
          if (!nl)
            return m.root;
          join.inputs[0] = nl;
        }
        if (!rightPreds.empty()) {
          const RelId nr = wrapOrMergeFilter(ctx, flt, join.inputs[1], rightPreds);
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

  // 33. DeclarativeAggregateEmptyKeysFold: keyed Aggregate over empty Values produces 0 rows
  registry.registerRule({
      "DeclarativeAggregateEmptyKeysFold",
      "aggregate",
      "Fold a grouped Aggregate (non-empty keys, no grouping sets) over empty Values to empty Values",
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

  // 34. DeclarativeDistinctOverUniqueRemove: drop DISTINCT over singleton or covered primary key
  registry.registerRule({
      "DeclarativeDistinctOverUniqueRemove",
      "distinct",
      "Remove redundant DISTINCT when input is at most one row or projection covers a non-null primary key",
      RelPattern::op(RelKind::Project, {RelPattern::any()}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &proj = p.nodes[id];
            if (!proj.distinct)
              return false;
            for (const RexId rk : proj.rexKeys) {
              if (rexHasSideEffects(p, rk))
                return false;
            }
            const auto &child = p.nodes[proj.inputs[0]];
            if (isSingletonRel(child))
              return true;
            return coversKnownPrimaryKey(p, proj, child);
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        RelNode proj = ctx.plan.nodes[m.captures[0]];
        proj.distinct = false;
        return appendNode(ctx, std::move(proj));
      },
  });

  // 35. DeclarativeSortOverSingletonRemove: eliminate side-effect-free Sort over <= 1 row
  registry.registerRule({
      "DeclarativeSortOverSingletonRemove",
      "sort",
      "Eliminate a side-effect-free Sort over a relation guaranteed to produce at most one row",
      RelPattern::op(RelKind::Sort, {RelPattern::any()}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &sort = p.nodes[id];
            const auto &child = p.nodes[sort.inputs[0]];
            if (!sameShape(sort.outputs, child.outputs) || !isSingletonRel(child))
              return false;
            for (const RexId rk : sort.rexKeys) {
              if (rexHasSideEffects(p, rk))
                return false;
            }
            return true;
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        return ctx.plan.nodes[m.captures[0]].inputs[0];
      },
  });

  // 36. DeclarativeSortMergeConsecutive: outer side-effect-free Sort supersedes inner Sort
  registry.registerRule({
      "DeclarativeSortMergeConsecutive",
      "sort",
      "Collapse consecutive side-effect-free Sort nodes by keeping the outer ordering",
      RelPattern::op(RelKind::Sort,
                     {RelPattern::op(RelKind::Sort, {RelPattern::any()}, true)}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &outer = p.nodes[id];
            const auto &inner = p.nodes[outer.inputs[0]];
            if (outer.rexKeys.empty() || inner.rexKeys.empty() ||
                outer.descending.size() != outer.rexKeys.size() ||
                outer.nullOrdering.size() != outer.rexKeys.size() ||
                !sameShape(outer.outputs, inner.outputs))
              return false;
            return allPureAndMovable(p, outer.rexKeys) &&
                   allPureAndMovable(p, inner.rexKeys);
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        RelNode outer = ctx.plan.nodes[m.captures[0]];
        const RelNode inner = ctx.plan.nodes[outer.inputs[0]];
        outer.inputs = inner.inputs;
        return appendNode(ctx, std::move(outer));
      },
  });

  // 37. DeclarativeJoinCommuteSmallBuild: commute Inner/Cross Join so strictly smaller side builds on right
  registry.registerRule({
      "DeclarativeJoinCommuteSmallBuild",
      "join",
      "Commute an Inner or Cross Join to place a strictly smaller input on the right build side",
      RelPattern::op(RelKind::Join, {RelPattern::any(), RelPattern::any()}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &join = p.nodes[id];
            if ((join.join != compiler::JoinKind::Inner &&
                 join.join != compiler::JoinKind::Cross) ||
                join.correlated || join.scalar || join.distinct || join.fixedOrder)
              return false;
            const auto &left = p.nodes[join.inputs[0]];
            const auto &right = p.nodes[join.inputs[1]];
            if (left.outputs.empty() || right.outputs.empty() ||
                join.outputs.size() != left.outputs.size() + right.outputs.size())
              return false;
            if (!isStrictlySmallerBuildCandidate(left, right))
              return false;
            for (const RexId pred : join.rexPredicates) {
              if (!pred || !rexIsMovable(p.rex, pred) || rexHasSideEffects(p, pred))
                return false;
            }
            return true;
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        const auto join = ctx.plan.nodes[m.captures[0]];
        const RelId leftId = join.inputs[0];
        const RelId rightId = join.inputs[1];
        const auto leftOutputs = ctx.plan.nodes[leftId].outputs;
        const auto rightOutputs = ctx.plan.nodes[rightId].outputs;
        const std::size_t leftW = leftOutputs.size();
        const std::size_t rightW = rightOutputs.size();

        std::vector<RexId> swappedPreds;
        swappedPreds.reserve(join.rexPredicates.size());
        for (const RexId pred : join.rexPredicates) {
          const RexId mapped = swapJoinInputRefs(ctx.plan.rex, pred, leftW, rightW);
          if (!mapped)
            return m.root;
          swappedPreds.push_back(mapped);
        }

        RelNode commuted = join;
        commuted.inputs = {rightId, leftId};
        commuted.outputs = rightOutputs;
        commuted.outputs.insert(commuted.outputs.end(), leftOutputs.begin(), leftOutputs.end());
        commuted.rexPredicates = std::move(swappedPreds);
        const RelId commutedId = appendNode(ctx, std::move(commuted));
        if (!commutedId)
          return m.root;

        RelNode restoreProj;
        restoreProj.kind = RelKind::Project;
        restoreProj.query = join.query;
        restoreProj.origin = join.origin;
        restoreProj.inputs = {commutedId};
        restoreProj.outputs = join.outputs;
        restoreProj.rexKeys.reserve(leftW + rightW);
        for (std::size_t i = 0; i < leftW; ++i) {
          RexNode ref;
          ref.kind = RexKind::InputRef;
          ref.inputOrdinal = rightW + i;
          ref.column = leftOutputs[i];
          restoreProj.rexKeys.push_back(ctx.plan.rex.intern(std::move(ref)));
        }
        for (std::size_t i = 0; i < rightW; ++i) {
          RexNode ref;
          ref.kind = RexKind::InputRef;
          ref.inputOrdinal = i;
          ref.column = rightOutputs[i];
          restoreProj.rexKeys.push_back(ctx.plan.rex.intern(std::move(ref)));
        }
        return appendNode(ctx, std::move(restoreProj));
      },
  });

  // 38. DeclarativeSemiJoinDuplicateRemove: remove redundant DISTINCT on the build side of SemiJoin
  registry.registerRule({
      "DeclarativeSemiJoinDuplicateRemove",
      "subquery",
      "Remove redundant DISTINCT pass-through Project from the existence-checked right side of a SemiJoin",
      RelPattern::op(RelKind::SemiJoin,
                     {RelPattern::any(),
                      RelPattern::op(RelKind::Project, {RelPattern::any()}, true)},
                     true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &semi = p.nodes[id];
            const auto &rightProj = p.nodes[semi.inputs[1]];
            const auto &rightChild = p.nodes[rightProj.inputs[0]];
            if (!rightProj.distinct || !sameShape(rightProj.outputs, rightChild.outputs))
              return false;
            if (!rightProj.rexKeys.empty() &&
                !isIdentityKeys(p.rex, rightProj.rexKeys, rightProj.outputs.size()))
              return false;
            for (const RexId rk : rightProj.rexKeys) {
              if (rexHasSideEffects(p, rk))
                return false;
            }
            return true;
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        RelNode semi = ctx.plan.nodes[m.captures[0]];
        const RelNode rightProj = ctx.plan.nodes[semi.inputs[1]];
        semi.inputs[1] = rightProj.inputs[0];
        return appendNode(ctx, std::move(semi));
      },
  });

  // 39. DeclarativeProjectMergeIdentity: collapse Project(Project(X)) directly to X when composed result is identity
  registry.registerRule({
      "DeclarativeProjectMergeIdentity",
      "project",
      "Collapse stacked side-effect-free Projects directly to the child when their composition is identity",
      RelPattern::op(RelKind::Project,
                     {RelPattern::op(RelKind::Project, {RelPattern::any()}, true)}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &outer = p.nodes[id];
            const auto &inner = p.nodes[outer.inputs[0]];
            if (outer.distinct || inner.distinct ||
                outer.rexKeys.empty() || inner.rexKeys.empty() ||
                outer.rexKeys.size() != outer.outputs.size() ||
                inner.rexKeys.size() != inner.outputs.size())
              return false;
            return allPureAndMovable(p, outer.rexKeys) &&
                   allPureAndMovable(p, inner.rexKeys);
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        const RelNode outer = ctx.plan.nodes[m.captures[0]];
        const RelNode inner = ctx.plan.nodes[outer.inputs[0]];
        const RelId baseId = inner.inputs[0];
        const RelNode base = ctx.plan.nodes[baseId];
        std::vector<RexId> composed;
        composed.reserve(outer.rexKeys.size());
        for (const RexId rk : outer.rexKeys) {
          const RexId mapped = rexRemapInputRefs(ctx.plan.rex, rk, inner.rexKeys);
          if (!mapped)
            return m.root;
          composed.push_back(mapped);
        }
        if (sameShape(outer.outputs, base.outputs) &&
            isIdentityKeys(ctx.plan.rex, composed, base.outputs.size())) {
          return baseId;
        }
        if (allRexKeysEqual(ctx.plan.rex, outer.rexKeys, composed) &&
            sameShape(inner.outputs, base.outputs)) {
          return m.root;
        }
        RelNode merged = outer;
        merged.inputs = {baseId};
        merged.rexKeys = std::move(composed);
        return appendNode(ctx, std::move(merged));
      },
  });

  // 40. DeclarativeCalcPushFilterBelowProject: split Calc(X) into Project(Filter(X))
  registry.registerRule({
      "DeclarativeCalcPushFilterBelowProject",
      "calc",
      "Split a side-effect-free Calc with both predicates and projection into Project(Filter(input))",
      RelPattern::op(RelKind::Calc, {RelPattern::any()}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &calc = p.nodes[id];
            if (calc.distinct || calc.rexPredicates.empty() || calc.rexKeys.empty() ||
                calc.rexKeys.size() != calc.outputs.size())
              return false;
            return allPureAndMovable(p, calc.rexPredicates) &&
                   allPureAndMovable(p, calc.rexKeys);
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        const RelNode calc = ctx.plan.nodes[m.captures[0]];
        const RelId childId = calc.inputs[0];
        const RelNode child = ctx.plan.nodes[childId];
        RelNode flt;
        flt.kind = RelKind::Filter;
        flt.query = calc.query;
        flt.origin = calc.origin;
        flt.inputs = {childId};
        flt.outputs = child.outputs;
        flt.rexPredicates = calc.rexPredicates;
        const RelId fltId = appendNode(ctx, std::move(flt));
        if (!fltId)
          return m.root;
        RelNode proj;
        proj.kind = RelKind::Project;
        proj.query = calc.query;
        proj.origin = calc.origin;
        proj.inputs = {fltId};
        proj.outputs = calc.outputs;
        proj.rexKeys = calc.rexKeys;
        return appendNode(ctx, std::move(proj));
      },
  });
}

} // namespace quesail::sql::optimizer
