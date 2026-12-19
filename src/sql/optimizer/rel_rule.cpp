#include "quesail/sql/optimizer/rel_rule.hpp"
#include "quesail/sql/optimizer/rex_equivalence.hpp"
#include "quesail/sql/optimizer/rex_ir_helpers.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <unordered_set>

namespace quesail::sql::optimizer {
namespace {

bool sameColRef(const ColumnRef &a, const ColumnRef &b) {
  return a.query == b.query && a.table == b.table && a.name == b.name;
}

bool sameOutputShape(const std::vector<ColumnRef> &a, const std::vector<ColumnRef> &b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), sameColRef);
}

bool matchImpl(const LogicalPlan &plan, RelId id, const RelPattern &pattern, RelMatch &out,
               std::size_t depth) {
  if (!id || id >= plan.nodes.size() || depth > 32)
    return false;
  const auto &node = plan.nodes[id];
  if (pattern.kind && node.kind != *pattern.kind)
    return false;
  if (!pattern.children.empty()) {
    if (pattern.exactArity ? node.inputs.size() != pattern.children.size()
                           : node.inputs.size() < pattern.children.size())
      return false;
  } else if (pattern.exactArity && !node.inputs.empty()) {
    return false;
  }
  if (pattern.predicate && !pattern.predicate(plan, id))
    return false;

  const std::size_t savedCaptures = out.captures.size();
  out.captures.push_back(id);
  for (std::size_t i = 0; i < pattern.children.size(); ++i) {
    if (!matchImpl(plan, node.inputs[i], pattern.children[i], out, depth + 1)) {
      out.captures.resize(savedCaptures);
      return false;
    }
  }
  return true;
}

bool isLiteralLimitNode(const RelNode &n) {
  auto valid = [](const std::optional<double> &x) {
    return x && std::isfinite(*x) && *x >= 0 && *x <= 9007199254740991. && std::floor(*x) == *x;
  };
  return !n.withTies && valid(n.rowOffset) &&
         (valid(n.rowLimit) || (!n.rowLimit && n.keys.empty() && n.rexKeys.empty()));
}

bool filterAlreadyHasRex(const LogicalPlan &plan, const RelNode &node, RexId candidate) {
  if (node.kind != RelKind::Filter)
    return false;
  for (const RexId existing : node.rexPredicates) {
    if (existing == candidate || plan.rex.structurallyEqual(existing, candidate))
      return true;
  }
  return false;
}

std::vector<RexId> freshPushPredicates(const LogicalPlan &plan, const RelNode &target,
                                       const std::vector<RexId> &candidates) {
  std::vector<RexId> out;
  for (const RexId cand : candidates) {
    if (!cand)
      continue;
    const auto &cn = plan.rex.get(cand);
    if (cn.kind == RexKind::Boolean && cn.boolValue)
      continue;
    if (filterAlreadyHasRex(plan, target, cand))
      continue;
    bool dup = false;
    for (const RexId kept : out) {
      if (kept == cand || plan.rex.structurallyEqual(kept, cand)) {
        dup = true;
        break;
      }
    }
    if (!dup)
      out.push_back(cand);
  }
  return out;
}

RelId defaultAppend(RelRuleContext &ctx, RelNode node) {
  if (ctx.appendNode)
    return ctx.appendNode(std::move(node));
  if (ctx.plan.nodes.size() >= ctx.maxNodes)
    return 0;
  ctx.plan.nodes.push_back(std::move(node));
  return static_cast<RelId>(ctx.plan.nodes.size() - 1);
}

} // namespace

bool matchRelPattern(const LogicalPlan &plan, RelId id, const RelPattern &pattern, RelMatch &out) {
  out = {};
  if (!id || id >= plan.nodes.size())
    return false;
  if (!matchImpl(plan, id, pattern, out, 0))
    return false;
  out.root = id;
  out.children = plan.nodes[id].inputs;
  return true;
}

void RelRuleRegistry::registerRule(RelRule rule) {
  const auto existing = nameIndex_.find(rule.name);
  if (existing != nameIndex_.end()) {
    const std::size_t idx = existing->second;
    rules_[idx] = std::move(rule);
    return;
  }
  const std::size_t idx = rules_.size();
  nameIndex_.emplace(rule.name, idx);
  enabled_.emplace(rule.name, rule.enabledByDefault);
  if (rule.pattern.kind)
    kindIndex_[static_cast<int>(*rule.pattern.kind)].push_back(idx);
  else
    wildcardRules_.push_back(idx);
  rules_.push_back(std::move(rule));
}

const RelRule *RelRuleRegistry::find(std::string_view name) const {
  const auto it = nameIndex_.find(std::string(name));
  return it == nameIndex_.end() ? nullptr : &rules_[it->second];
}

bool RelRuleRegistry::setEnabled(std::string_view name, bool enabled) {
  const auto it = enabled_.find(std::string(name));
  if (it == enabled_.end())
    return false;
  it->second = enabled;
  return true;
}

bool RelRuleRegistry::isEnabled(std::string_view name) const {
  const auto it = enabled_.find(std::string(name));
  return it != enabled_.end() && it->second;
}

RelId RelRuleRegistry::applyNode(
    RelRuleContext &ctx, RelId id,
    std::vector<RuleEvent> *events,
    std::unordered_map<std::string, RelRuleStat> *stats) const {
  if (!id || id >= ctx.plan.nodes.size())
    return id;
  RelId current = id;
  auto tryBucket = [&](const std::vector<std::size_t> &indices) {
    for (const std::size_t idx : indices) {
      const auto &rule = rules_[idx];
      if (!isEnabled(rule.name) || !rule.apply)
        continue;
      RelMatch match;
      if (!matchRelPattern(ctx.plan, current, rule.pattern, match))
        continue;
      const auto t0 = std::chrono::steady_clock::now();
      const RelId after = rule.apply(ctx, match);
      const auto t1 = std::chrono::steady_clock::now();
      const double micros =
          std::chrono::duration<double, std::micro>(t1 - t0).count();
      if (stats) {
        auto &st = (*stats)[rule.name];
        st.name = rule.name;
        ++st.attempts;
        st.elapsedMicros += micros;
        if (after && after != current)
          ++st.hits;
      }
      if (after && after != current) {
        if (events)
          events->push_back({rule.name, rule.reason, 0, current, after, true, false});
        current = after;
      }
    }
  };
  const int kindKey = static_cast<int>(ctx.plan.nodes[current].kind);
  if (const auto it = kindIndex_.find(kindKey); it != kindIndex_.end())
    tryBucket(it->second);
  tryBucket(wildcardRules_);
  return current;
}

RelRuleRunResult RelRuleRegistry::runFixedPoint(RelRuleContext &ctx, RelId root,
                                                std::size_t maxPasses) const {
  RelRuleRunResult result;
  result.root = root;
  if (!root || root >= ctx.plan.nodes.size() || maxPasses == 0)
    return result;

  std::unordered_map<std::string, RelRuleStat> statMap;
  for (std::size_t pass = 0; pass < maxPasses; ++pass) {
    std::unordered_map<RelId, RelId> memo;
    std::unordered_set<RelId> active;
    auto visit = [&](auto &self, RelId id, std::size_t depth) -> RelId {
      if (!id || id >= ctx.plan.nodes.size() || depth > 64)
        return id;
      if (const auto it = memo.find(id); it != memo.end())
        return it->second;
      if (!active.insert(id).second)
        return id;
      struct Leave {
        std::unordered_set<RelId> &a;
        RelId v;
        ~Leave() { a.erase(v); }
      } leave{active, id};

      RelNode copy = ctx.plan.nodes[id];
      bool changed = false;
      for (RelId &child : copy.inputs) {
        const RelId nextChild = self(self, child, depth + 1);
        if (nextChild != child) {
          child = nextChild;
          changed = true;
        }
      }
      RelId cur = id;
      if (changed) {
        const RelId rebuilt = defaultAppend(ctx, std::move(copy));
        if (rebuilt)
          cur = rebuilt;
      }
      cur = applyNode(ctx, cur, &result.events, &statMap);
      memo[id] = cur;
      return cur;
    };

    const RelId nextRoot = visit(visit, result.root, 0);
    ++result.passes;
    if (nextRoot == result.root)
      break;
    result.root = nextRoot;
  }

  result.totalHits = result.events.size();
  result.stats.reserve(statMap.size());
  for (auto &kv : statMap)
    result.stats.push_back(std::move(kv.second));
  std::sort(result.stats.begin(), result.stats.end(),
            [](const RelRuleStat &a, const RelRuleStat &b) { return a.name < b.name; });
  return result;
}

void registerBuiltinDeclarativeRules(RelRuleRegistry &registry) {
  // 1. DeclarativeFilterMerge: collapse stacked pure-Rex Filter(Filter(X))
  registry.registerRule({
      "DeclarativeFilterMerge",
      "predicate",
      "声明式规则合并连续的纯 Rex 过滤算子",
      RelPattern::op(RelKind::Filter, {RelPattern::op(RelKind::Filter, {RelPattern::any()}, true)}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &outer = p.nodes[id];
            const auto &inner = p.nodes[outer.inputs[0]];
            return outer.predicates.empty() && inner.predicates.empty() &&
                   !outer.rexPredicates.empty() && !inner.rexPredicates.empty() &&
                   sameOutputShape(outer.outputs, inner.outputs);
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        const auto &outer = ctx.plan.nodes[m.captures[0]];
        const auto &inner = ctx.plan.nodes[m.captures[1]];
        RelNode merged = outer;
        merged.inputs = inner.inputs;
        merged.rexPredicates = inner.rexPredicates;
        merged.rexPredicates.insert(merged.rexPredicates.end(),
                                    outer.rexPredicates.begin(), outer.rexPredicates.end());
        return defaultAppend(ctx, std::move(merged));
      },
  });

  // 2. DeclarativeJoinEquivPushdown: push derived single-side equivalence predicates onto Join inputs
  registry.registerRule({
      "DeclarativeJoinEquivPushdown",
      "join",
      "声明式规则通过 Rex 等价类将派生单边条件推至内连接输入",
      RelPattern::op(RelKind::Join, {RelPattern::any(), RelPattern::any()}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &j = p.nodes[id];
            return j.join == compiler::JoinKind::Inner && !j.correlated && !j.scalar &&
                   !j.rexPredicates.empty() && p.rex.size() < 32768;
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        const auto join = ctx.plan.nodes[m.captures[0]];
        const auto &left = ctx.plan.nodes[join.inputs[0]];
        const auto &right = ctx.plan.nodes[join.inputs[1]];
        RexSimplifyContext joinCtx;
        joinCtx.unknownAsFalse = true;
        joinCtx.dialect = {ctx.plan.program.sourceDialect, ctx.plan.program.sourceExtension};
        const auto pushPair = extractPushableJoinPredicates(
            ctx.plan.rex, join.rexPredicates, left.outputs.size(), joinCtx);
        const auto newLeft = freshPushPredicates(ctx.plan, left, pushPair.first);
        const auto newRight = freshPushPredicates(ctx.plan, right, pushPair.second);
        if (newLeft.empty() && newRight.empty())
          return m.root;
        auto wrap = [&](RelId childId, std::vector<RexId> preds) -> RelId {
          const RelNode child = ctx.plan.nodes[childId];
          if (child.kind == RelKind::Filter) {
            RelNode merged = child;
            merged.rexPredicates.insert(merged.rexPredicates.end(), preds.begin(), preds.end());
            return defaultAppend(ctx, std::move(merged));
          }
          RelNode flt;
          flt.kind = RelKind::Filter;
          flt.query = join.query;
          flt.origin = join.origin;
          flt.inputs = {childId};
          flt.outputs = child.outputs;
          flt.rexPredicates = std::move(preds);
          return defaultAppend(ctx, std::move(flt));
        };
        RelNode updated = join;
        if (!newLeft.empty()) {
          const RelId nl = wrap(join.inputs[0], newLeft);
          if (!nl) return m.root;
          updated.inputs[0] = nl;
        }
        if (!newRight.empty()) {
          const RelId nr = wrap(join.inputs[1], newRight);
          if (!nr) return m.root;
          updated.inputs[1] = nr;
        }
        return defaultAppend(ctx, std::move(updated));
      },
  });

  // 3. DeclarativeProjectRemoveIdentity: drop pass-through Rex Project(X) -> X
  registry.registerRule({
      "DeclarativeProjectRemoveIdentity",
      "project",
      "声明式规则消除恒等 Rex 投影算子",
      RelPattern::op(RelKind::Project, {RelPattern::any()}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &proj = p.nodes[id];
            const auto &child = p.nodes[proj.inputs[0]];
            if (proj.rexKeys.empty() || proj.rexKeys.size() != proj.outputs.size() ||
                !sameOutputShape(proj.outputs, child.outputs))
              return false;
            for (std::size_t i = 0; i < proj.rexKeys.size(); ++i) {
              const RexId rid = proj.rexKeys[i];
              if (!rid || rid >= p.rex.nodes.size())
                return false;
              const auto &rn = p.rex.get(rid);
              if (rn.kind != RexKind::InputRef || rn.inputOrdinal != i)
                return false;
            }
            return true;
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        return ctx.plan.nodes[m.captures[0]].inputs[0];
      },
  });

  // 4. DeclarativeLimitMerge: fold stacked literal Limit(Limit(X))
  registry.registerRule({
      "DeclarativeLimitMerge",
      "limit",
      "声明式规则合并连续的字面量 LIMIT/OFFSET 算子",
      RelPattern::op(RelKind::Limit, {RelPattern::op(RelKind::Limit, {RelPattern::any()}, true)}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &outer = p.nodes[id];
            const auto &inner = p.nodes[outer.inputs[0]];
            return isLiteralLimitNode(outer) && isLiteralLimitNode(inner) &&
                   (*outer.rowOffset + *inner.rowOffset <= 9007199254740991.);
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        const auto &outer = ctx.plan.nodes[m.captures[0]];
        const auto &inner = ctx.plan.nodes[m.captures[1]];
        RelNode merged = outer;
        merged.inputs = inner.inputs;
        merged.rowOffset = *outer.rowOffset + *inner.rowOffset;
        if (inner.rowLimit) {
          const double rem = std::max(0., *inner.rowLimit - *outer.rowOffset);
          merged.rowLimit = outer.rowLimit ? std::min(*outer.rowLimit, rem) : rem;
        }
        merged.keys.clear();
        merged.rexKeys.clear();
        return defaultAppend(ctx, std::move(merged));
      },
  });

  // 5. DeclarativeMarkJoinToSemiOrAnti: 3-level pattern Project(Filter(mark, MarkJoin(L, R)))
  registry.registerRule({
      "DeclarativeMarkJoinToSemiOrAnti",
      "subquery",
      "声明式 3 层模式规则将仅按标记列过滤的 MarkJoin 化简为 SemiJoin/AntiJoin",
      RelPattern::op(
          RelKind::Project,
          {RelPattern::op(
              RelKind::Filter,
              {RelPattern::op(RelKind::MarkJoin, {RelPattern::any(), RelPattern::any()}, true)},
              true)},
          true),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        const auto &proj = ctx.plan.nodes[m.captures[0]];
        const auto &flt = ctx.plan.nodes[m.captures[1]];
        const auto &mark = ctx.plan.nodes[m.captures[2]];
        if (mark.inputs.size() != 2 || mark.outputs.empty())
          return m.root;
        const std::size_t markOrd = mark.outputs.size() - 1;
        const auto &left = ctx.plan.nodes[mark.inputs[0]];
        if (!sameOutputShape(proj.outputs, left.outputs) || proj.rexKeys.size() != left.outputs.size())
          return m.root;
        for (std::size_t i = 0; i < proj.rexKeys.size(); ++i) {
          const RexId rk = proj.rexKeys[i];
          if (!rk || rk >= ctx.plan.rex.nodes.size())
            return m.root;
          const auto &rn = ctx.plan.rex.get(rk);
          if (rn.kind != RexKind::InputRef || rn.inputOrdinal != i)
            return m.root;
        }
        if (flt.rexPredicates.size() != 1 || !flt.predicates.empty())
          return m.root;
        const RexId pred = flt.rexPredicates[0];
        if (!pred || pred >= ctx.plan.rex.nodes.size())
          return m.root;
        const auto &pn = ctx.plan.rex.get(pred);
        bool toAnti = false;
        if (pn.kind == RexKind::InputRef && pn.inputOrdinal == markOrd) {
          toAnti = false;
        } else if (pn.kind == RexKind::Not && pn.args.size() == 1 && !mark.distinct) {
          const auto &inner = ctx.plan.rex.get(pn.args[0]);
          if (inner.kind != RexKind::InputRef || inner.inputOrdinal != markOrd)
            return m.root;
          toAnti = true;
        } else {
          return m.root;
        }
        RelNode simplified = mark;
        simplified.kind = toAnti ? RelKind::AntiJoin : RelKind::SemiJoin;
        simplified.distinct = false;
        simplified.outputs = left.outputs;
        return defaultAppend(ctx, std::move(simplified));
      },
  });

  // 6. DeclarativeFilterDropTrue: remove constant TRUE Rex predicates; collapse empty Filter
  registry.registerRule({
      "DeclarativeFilterDropTrue",
      "predicate",
      "声明式规则移除恒为 TRUE 的纯 Rex 过滤条件并消除空 Filter",
      RelPattern::op(RelKind::Filter, {RelPattern::any()}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &flt = p.nodes[id];
            const auto &child = p.nodes[flt.inputs[0]];
            return flt.predicates.empty() && !flt.rexPredicates.empty() &&
                   sameOutputShape(flt.outputs, child.outputs);
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        const auto &flt = ctx.plan.nodes[m.captures[0]];
        RexSimplifyContext sctx;
        sctx.unknownAsFalse = true;
        sctx.dialect = {ctx.plan.program.sourceDialect, ctx.plan.program.sourceExtension};
        std::vector<RexId> kept;
        kept.reserve(flt.rexPredicates.size());
        bool changed = false;
        for (const RexId rid : flt.rexPredicates) {
          const auto truth = rexEvaluateConstantTruth(ctx.plan.rex, rid, sctx);
          if (truth && *truth == 1) {
            changed = true;
            continue;
          }
          kept.push_back(rid);
        }
        if (!changed) return m.root;
        if (kept.empty()) return flt.inputs[0];
        RelNode updated = flt;
        updated.rexPredicates = std::move(kept);
        return defaultAppend(ctx, std::move(updated));
      },
  });

  // 7. DeclarativeFilterDeduplicate: remove structurally duplicate pure-Rex predicates
  registry.registerRule({
      "DeclarativeFilterDeduplicate",
      "predicate",
      "声明式规则对纯 Rex Filter 的结构等价谓词去重",
      RelPattern::op(RelKind::Filter, {RelPattern::any()}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &flt = p.nodes[id];
            return flt.predicates.empty() && flt.rexPredicates.size() >= 2;
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        const auto &flt = ctx.plan.nodes[m.captures[0]];
        std::vector<RexId> unique;
        unique.reserve(flt.rexPredicates.size());
        for (const RexId rid : flt.rexPredicates) {
          if (!rid || !rexIsMovable(ctx.plan.rex, rid)) {
            unique.push_back(rid);
            continue;
          }
          const bool dup = std::any_of(unique.begin(), unique.end(), [&](RexId prev) {
            return prev == rid || ctx.plan.rex.structurallyEqual(prev, rid);
          });
          if (!dup) unique.push_back(rid);
        }
        if (unique.size() == flt.rexPredicates.size()) return m.root;
        RelNode updated = flt;
        updated.rexPredicates = std::move(unique);
        return defaultAppend(ctx, std::move(updated));
      },
  });

  // 8. DeclarativeSortRemoveRedundant: collapse identical stacked pure-Rex Sort(Sort(X))
  registry.registerRule({
      "DeclarativeSortRemoveRedundant",
      "sort",
      "声明式规则消除外层被内层完全覆盖的冗余纯 Rex Sort",
      RelPattern::op(RelKind::Sort, {RelPattern::op(RelKind::Sort, {RelPattern::any()}, true)}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &outer = p.nodes[id];
            const auto &inner = p.nodes[outer.inputs[0]];
            if (!outer.keys.empty() || !inner.keys.empty() ||
                outer.rexKeys.empty() || outer.rexKeys.size() != inner.rexKeys.size() ||
                outer.descending != inner.descending ||
                outer.nullOrdering != inner.nullOrdering ||
                !sameOutputShape(outer.outputs, inner.outputs))
              return false;
            for (std::size_t i = 0; i < outer.rexKeys.size(); ++i) {
              if (!rexIsMovable(p.rex, outer.rexKeys[i]) ||
                  !p.rex.structurallyEqual(outer.rexKeys[i], inner.rexKeys[i]))
                return false;
            }
            return true;
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        return ctx.plan.nodes[m.captures[0]].inputs[0];
      },
  });

  // 9. DeclarativeSortDeduplicateKeys: drop duplicate trailing pure-Rex ORDER BY keys
  registry.registerRule({
      "DeclarativeSortDeduplicateKeys",
      "sort",
      "声明式规则消除纯 Rex Sort 中重复出现的排序键",
      RelPattern::op(RelKind::Sort, {RelPattern::any()}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &sort = p.nodes[id];
            return sort.keys.empty() && sort.rexKeys.size() >= 2 &&
                   sort.descending.size() == sort.rexKeys.size() &&
                   sort.nullOrdering.size() == sort.rexKeys.size();
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        const auto &sort = ctx.plan.nodes[m.captures[0]];
        RelNode updated = sort;
        updated.rexKeys.clear();
        updated.descending.clear();
        updated.nullOrdering.clear();
        for (std::size_t i = 0; i < sort.rexKeys.size(); ++i) {
          const RexId rk = sort.rexKeys[i];
          const bool movable = rexIsMovable(ctx.plan.rex, rk);
          const bool dup = movable && std::any_of(
              updated.rexKeys.begin(), updated.rexKeys.end(),
              [&](RexId prev) { return prev == rk || ctx.plan.rex.structurallyEqual(prev, rk); });
          if (dup) continue;
          updated.rexKeys.push_back(rk);
          updated.descending.push_back(sort.descending[i]);
          updated.nullOrdering.push_back(sort.nullOrdering[i]);
        }
        if (updated.rexKeys.size() == sort.rexKeys.size()) return m.root;
        return defaultAppend(ctx, std::move(updated));
      },
  });

  // 10. DeclarativeCalcRemoveIdentity: remove pass-through Calc(X) -> X
  registry.registerRule({
      "DeclarativeCalcRemoveIdentity",
      "calc",
      "声明式规则消除无过滤且恒等投影的 Calc 算子",
      RelPattern::op(RelKind::Calc, {RelPattern::any()}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &calc = p.nodes[id];
            const auto &child = p.nodes[calc.inputs[0]];
            if (!calc.predicates.empty() || !calc.rexPredicates.empty() ||
                !sameOutputShape(calc.outputs, child.outputs))
              return false;
            if (calc.keys.empty() && calc.rexKeys.empty()) return true;
            if (!calc.keys.empty() || calc.rexKeys.size() != calc.outputs.size()) return false;
            for (std::size_t i = 0; i < calc.rexKeys.size(); ++i) {
              const RexId rid = calc.rexKeys[i];
              if (!rid || rid >= p.rex.nodes.size()) return false;
              const auto &rn = p.rex.get(rid);
              if (rn.kind != RexKind::InputRef || rn.inputOrdinal != i) return false;
            }
            return true;
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        return ctx.plan.nodes[m.captures[0]].inputs[0];
      },
  });

  // 11. DeclarativeProjectMergeRex: compose pure-Rex Project(Project(X))
  registry.registerRule({
      "DeclarativeProjectMergeRex",
      "project",
      "声明式规则合并连续的纯 Rex 投影算子并重映射 InputRef",
      RelPattern::op(RelKind::Project, {RelPattern::op(RelKind::Project, {RelPattern::any()}, true)}, true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &outer = p.nodes[id];
            const auto &inner = p.nodes[outer.inputs[0]];
            return outer.keys.empty() && inner.keys.empty() &&
                   !outer.rexKeys.empty() && !inner.rexKeys.empty() &&
                   outer.rexKeys.size() == outer.outputs.size() &&
                   inner.rexKeys.size() == inner.outputs.size();
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        const auto &outer = ctx.plan.nodes[m.captures[0]];
        const auto &inner = ctx.plan.nodes[m.captures[1]];
        for (const RexId rk : inner.rexKeys) {
          if (!rexIsMovable(ctx.plan.rex, rk)) return m.root;
        }
        std::vector<RexId> composed;
        composed.reserve(outer.rexKeys.size());
        for (const RexId rk : outer.rexKeys) {
          const RexId mapped = rexRemapInputRefs(ctx.plan.rex, rk, inner.rexKeys);
          if (!mapped) return m.root;
          composed.push_back(mapped);
        }
        RelNode merged = outer;
        merged.inputs = inner.inputs;
        merged.rexKeys = std::move(composed);
        return defaultAppend(ctx, std::move(merged));
      },
  });

  // 12. DeclarativeSimplifyOuterJoinRex: reduce outer joins via 3-valued Rex null-rejection
  registry.registerRule({
      "DeclarativeSimplifyOuterJoinRex",
      "join",
      "声明式规则基于 Rex 三值逻辑拒空性化简外连接类型",
      RelPattern::op(RelKind::Filter,
                     {RelPattern::op(RelKind::Join, {RelPattern::any(), RelPattern::any()}, true)},
                     true)
          .where([](const LogicalPlan &p, RelId id) {
            const auto &flt = p.nodes[id];
            const auto &join = p.nodes[flt.inputs[0]];
            return flt.predicates.empty() && !flt.rexPredicates.empty() &&
                   !join.distinct && !join.fixedOrder && !join.correlated && !join.scalar &&
                   (join.join == compiler::JoinKind::Left ||
                    join.join == compiler::JoinKind::Right ||
                    join.join == compiler::JoinKind::Full);
          }),
      true,
      [](RelRuleContext &ctx, const RelMatch &m) -> RelId {
        const auto &flt = ctx.plan.nodes[m.captures[0]];
        RelNode join = ctx.plan.nodes[m.captures[1]];
        const std::size_t leftCount = ctx.plan.nodes[join.inputs[0]].outputs.size();
        const std::size_t rightCount = ctx.plan.nodes[join.inputs[1]].outputs.size();
        bool rejectsNullLeft = false, rejectsNullRight = false;
        for (const RexId pred : flt.rexPredicates) {
          for (std::size_t i = 0; i < leftCount && !rejectsNullLeft; ++i) {
            if (rexIsNullRejecting(ctx.plan.rex, pred, i)) rejectsNullLeft = true;
          }
          for (std::size_t i = 0; i < rightCount && !rejectsNullRight; ++i) {
            if (rexIsNullRejecting(ctx.plan.rex, pred, leftCount + i)) rejectsNullRight = true;
          }
        }
        auto reduced = join.join;
        if (join.join == compiler::JoinKind::Full) {
          if (rejectsNullLeft && rejectsNullRight) reduced = compiler::JoinKind::Inner;
          else if (rejectsNullLeft) reduced = compiler::JoinKind::Left;
          else if (rejectsNullRight) reduced = compiler::JoinKind::Right;
        } else if ((join.join == compiler::JoinKind::Left && rejectsNullRight) ||
                   (join.join == compiler::JoinKind::Right && rejectsNullLeft)) {
          reduced = compiler::JoinKind::Inner;
        }
        if (reduced == join.join) return m.root;
        join.join = reduced;
        RelNode updatedFilter = flt;
        updatedFilter.inputs[0] = defaultAppend(ctx, std::move(join));
        if (!updatedFilter.inputs[0]) return m.root;
        return defaultAppend(ctx, std::move(updatedFilter));
      },
  });
}

RelId RelRuleRegistry::applyNamedRule(RelRuleContext &ctx, RelId id, std::string_view name) const {
  if (!id || id >= ctx.plan.nodes.size() || !isEnabled(name))
    return id;
  const RelRule *rule = find(name);
  if (!rule || !rule->apply)
    return id;
  RelMatch match;
  if (!matchRelPattern(ctx.plan, id, rule->pattern, match))
    return id;
  const RelId next = rule->apply(ctx, match);
  return (next && next != id) ? next : id;
}

RelRuleRegistry defaultDeclarativeRelRules() {
  RelRuleRegistry reg;
  registerBuiltinDeclarativeRules(reg);
  return reg;
}

const RelRuleRegistry &sharedDeclarativeRelRules() {
  static const RelRuleRegistry kShared = defaultDeclarativeRelRules();
  return kShared;
}

} // namespace quesail::sql::optimizer
