#include "optimizer_internal.hpp"
#include "quesail/sql/optimizer/cost_model.hpp"

#include <algorithm>
#include <cmath>
#include <tuple>
#include <vector>

namespace quesail::sql::optimizer {
namespace {
bool singleton(JoinMask set) { return set && !(set & (set-1)); }

struct Choice {
  double score = 0, rows = 0, width = 0;
  unsigned cartesian = 0;
  bool available = false;
};

double bounded(double value) {
  return std::clamp(value,0.,1e18);
}
} // namespace

JoinOrder searchJoinOrder(PlannerContext &context, const std::vector<JoinSearchInput> &inputs,
                          const std::vector<JoinSearchTerm> &terms, bool leftDeep) {
  if (inputs.size()<2 || inputs.size()>maxJoinSearchInputs) return {};
  const auto states=std::size_t{1}<<inputs.size();
  context.charge(states*(sizeof(Choice)+sizeof(JoinMask)));
  std::vector<Choice> best(states);
  JoinOrder result;
  result.left.resize(states);
  for (std::size_t i=0; i<inputs.size(); ++i) {
    const auto subset=JoinMask{1}<<i;
    auto rows=inputs[i].rows;
    for (const auto &term:terms)
      if (term.inputs==subset) rows=bounded(rows*term.selectivity);
    best[subset]={0,rows,inputs[i].rowBytes,0,true};
  }

  for (JoinMask subset=1; subset<states; ++subset) {
    context.stop();
    if (singleton(subset)) continue;
    for (auto left=JoinMask((subset-1)&subset); left; left=JoinMask((left-1)&subset)) {
      context.stop();
      const auto right=JoinMask(subset^left);
      if (!best[left].available || !best[right].available || (leftDeep && !singleton(right)))
        continue;
      const auto &a=best[left], &b=best[right];
      Choice step;
      step.available=true;
      step.rows=bounded(a.rows*b.rows);
      step.width=a.width+b.width;
      bool connected=false;
      for (const auto &term:terms) {
        // Apply a condition exactly once, when its entire relation set
        // first spans both children of a join.
        if ((term.inputs&subset)==term.inputs && (term.inputs&left) && (term.inputs&right)) {
          step.rows=bounded(step.rows*term.selectivity);
          connected=true;
        }
      }
      step.cartesian=a.cartesian+b.cartesian+!connected;
      const auto buildBytes=bounded(b.rows*b.width);
      const auto &options=context.options;
      const auto spill=buildBytes>options.memoryBytes?2*buildBytes/options.pageBytes:0.;
      step.score=bounded(a.score+b.score+
          Cost{bounded(a.rows+b.rows+step.rows),spill,buildBytes}.score(options.weights));
      auto &current=best[subset];
      if (!current.available || std::tie(step.cartesian,step.score)<std::tie(current.cartesian,current.score)) {
        current=step;
        result.left[subset]=left;
      }
    }
  }
  if (!best.back().available) return {};
  return result;
}

namespace {

bool isConnectedMask(JoinMask mask, const std::vector<JoinMask> &adj) {
  if (!mask) return false;
  if (singleton(mask)) return true;
  // Find lowest set bit as seed.
  JoinMask visited = mask & static_cast<JoinMask>(~mask + 1u);
  JoinMask frontier = visited;
  while (frontier) {
    JoinMask next = 0;
    for (std::size_t i = 0; i < adj.size(); ++i) {
      if (frontier & (JoinMask{1} << i)) {
        next = static_cast<JoinMask>(next | (adj[i] & mask & static_cast<JoinMask>(~visited)));
      }
    }
    visited = static_cast<JoinMask>(visited | next);
    frontier = next;
  }
  return visited == mask;
}

int popcountMask(JoinMask mask) {
  int c = 0;
  while (mask) {
    mask = static_cast<JoinMask>(mask & (mask - 1u));
    ++c;
  }
  return c;
}

double resolveEdgeOutputRows(double leftRows,
                             double rightRows,
                             const JoinEdge &edge,
                             const std::vector<JoinRelation> &relations) {
  if (edge.selectivity > 0.0 && std::isfinite(edge.selectivity)) {
    return bounded(leftRows * rightRows * std::clamp(edge.selectivity, 1e-9, 1.0));
  }
  double leftNdv = 0.0;
  double rightNdv = 0.0;
  if (!edge.leftColumn.empty() && edge.leftIndex < relations.size()) {
    if (const auto *col = relations[edge.leftIndex].stats.findColumn(edge.leftColumn)) {
      leftNdv = col->ndv;
    }
  }
  if (!edge.rightColumn.empty() && edge.rightIndex < relations.size()) {
    if (const auto *col = relations[edge.rightIndex].stats.findColumn(edge.rightColumn)) {
      rightNdv = col->ndv;
    }
  }
  return estimateJoinCardinality(leftRows, rightRows, leftNdv, rightNdv, 0.1);
}

struct DpChoice {
  double totalCost = 0.0;
  double selfCost = 0.0;
  double rows = 0.0;
  double rowBytes = 0.0;
  unsigned cartesianCount = 0;
  bool stepCartesian = false;
  bool available = false;
  JoinMask leftMask = 0;
  JoinMask rightMask = 0;
  PhysicalKind physicalJoin = PhysicalKind::HashJoin;
  bool buildLeft = false;
};

int buildDpTree(JoinMask mask,
                const std::vector<DpChoice> &best,
                const std::vector<JoinRelation> &relations,
                JoinOrderPlan &plan) {
  const auto &choice = best[mask];
  if (singleton(mask)) {
    std::size_t relIdx = 0;
    while (((JoinMask{1} << relIdx) & mask) == 0) ++relIdx;
    JoinOrderNode leaf;
    leaf.isLeaf = true;
    leaf.relationIndex = relIdx;
    leaf.rows = choice.rows;
    leaf.rowBytes = choice.rowBytes;
    leaf.selfCost = 0.0;
    leaf.totalCost = 0.0;
    const int id = static_cast<int>(plan.nodes.size());
    plan.nodes.push_back(leaf);
    plan.relationOrder.push_back(relIdx);
    return id;
  }
  const int l = buildDpTree(choice.leftMask, best, relations, plan);
  const int r = buildDpTree(choice.rightMask, best, relations, plan);
  JoinOrderNode node;
  node.isLeaf = false;
  node.left = l;
  node.right = r;
  node.rows = choice.rows;
  node.rowBytes = choice.rowBytes;
  node.selfCost = choice.selfCost;
  node.totalCost = choice.totalCost;
  node.cartesian = choice.stepCartesian;
  node.physicalJoin = choice.physicalJoin;
  node.buildLeft = choice.buildLeft;
  const int id = static_cast<int>(plan.nodes.size());
  plan.nodes.push_back(node);
  return id;
}

} // namespace

JoinOrderPlan solveJoinOrderDP(const std::vector<JoinRelation> &relations,
                               const std::vector<JoinEdge> &edges,
                               const PlannerOptions &options,
                               bool leftDeep) {
  JoinOrderPlan plan;
  plan.leftDeep = leftDeep;
  const std::size_t n = relations.size();
  if (n < 2 || n > maxDpJoinRelations) return plan;

  const JoinMask states = static_cast<JoinMask>(std::size_t{1} << n);
  std::vector<JoinMask> adj(n, 0);
  std::vector<JoinEdge> validEdges;
  validEdges.reserve(edges.size());
  for (const auto &e : edges) {
    if (e.leftIndex >= n || e.rightIndex >= n || e.leftIndex == e.rightIndex) continue;
    adj[e.leftIndex] = static_cast<JoinMask>(adj[e.leftIndex] | (JoinMask{1} << e.rightIndex));
    adj[e.rightIndex] = static_cast<JoinMask>(adj[e.rightIndex] | (JoinMask{1} << e.leftIndex));
    validEdges.push_back(e);
  }

  std::vector<bool> connected(states, false);
  std::vector<std::vector<JoinMask>> bySize(n + 1);
  for (JoinMask mask = 1; mask < states; ++mask) {
    connected[mask] = isConnectedMask(mask, adj);
    bySize[static_cast<std::size_t>(popcountMask(mask))].push_back(mask);
  }

  CostModelContext ctx;
  ctx.pageBytes = std::max(1.0, options.pageBytes);
  ctx.memoryBytes = std::max(1.0, options.memoryBytes);
  ctx.networkByteCost = std::max(0.0, options.networkByteCost);
  ctx.parallelPartitions = std::max<std::size_t>(1, options.parallelPartitions);
  DefaultCostModel costModel;

  std::vector<DpChoice> best(states);
  for (std::size_t i = 0; i < n; ++i) {
    const JoinMask m = static_cast<JoinMask>(JoinMask{1} << i);
    const double rows = relations[i].rows > 0.0
                            ? relations[i].rows
                            : std::max(0.0, relations[i].stats.rows);
    const double width = relations[i].rowBytes > 0.0
                             ? relations[i].rowBytes
                             : std::max(1.0, relations[i].stats.averageRowBytes);
    DpChoice leaf;
    leaf.available = true;
    leaf.rows = bounded(rows);
    leaf.rowBytes = width;
    best[m] = leaf;
  }

  for (std::size_t sz = 2; sz <= n; ++sz) {
    for (const JoinMask subset : bySize[sz]) {
      const bool subsetConnected = connected[subset];
      auto &current = best[subset];

      auto trySplit = [&](JoinMask left, JoinMask right, bool requireConnected) {
        if (!best[left].available || !best[right].available) return;
        if (leftDeep && !singleton(right)) return;
        if (requireConnected && (!connected[left] || !connected[right])) return;

        // Collect all edges crossing between left and right.
        std::size_t crossEdgeCount = 0;
        double estRows = bounded(best[left].rows * best[right].rows);
        for (const auto &e : validEdges) {
          const JoinMask lbit = static_cast<JoinMask>(JoinMask{1} << e.leftIndex);
          const JoinMask rbit = static_cast<JoinMask>(JoinMask{1} << e.rightIndex);
          const bool crosses = ((lbit & left) && (rbit & right)) ||
                               ((lbit & right) && (rbit & left));
          if (!crosses) continue;
          if (crossEdgeCount == 0) {
            estRows = resolveEdgeOutputRows(best[left].rows, best[right].rows, e, relations);
          } else {
            // Additional correlation-discounted join predicate between already-joined sets.
            double extraSel = 0.25;
            if (e.selectivity > 0.0 && std::isfinite(e.selectivity)) {
              extraSel = std::clamp(e.selectivity, 1e-6, 1.0);
            } else {
              const auto *lc = !e.leftColumn.empty()
                                   ? relations[e.leftIndex].stats.findColumn(e.leftColumn)
                                   : nullptr;
              const auto *rc = !e.rightColumn.empty()
                                   ? relations[e.rightIndex].stats.findColumn(e.rightColumn)
                                   : nullptr;
              const double ndv = std::max(lc ? lc->ndv : 0.0, rc ? rc->ndv : 0.0);
              if (ndv > 1.0) extraSel = std::clamp(1.0 / ndv, 1e-6, 1.0);
            }
            estRows = bounded(estRows * extraSel);
          }
          ++crossEdgeCount;
        }
        if (requireConnected && crossEdgeCount == 0) return;

        const bool isCart = (crossEdgeCount == 0);
        const std::size_t predCount = std::max<std::size_t>(1, crossEdgeCount);

        // Choose cheaper physical join operator / build side via DefaultCostModel.
        PhysicalKind chosenKind = PhysicalKind::HashJoin;
        bool chosenBuildLeft = false;
        double selfCost = 0.0;
        if (isCart) {
          chosenKind = PhysicalKind::NestedLoopJoin;
          selfCost = costModel
                         .estimateJoin(ctx, PhysicalKind::NestedLoopJoin,
                                       best[left].rows, best[left].rowBytes,
                                       best[right].rows, best[right].rowBytes,
                                       estRows, 1, false)
                         .score(options.weights);
        } else {
          const double hashRight =
              costModel
                  .estimateJoin(ctx, PhysicalKind::HashJoin,
                                best[left].rows, best[left].rowBytes,
                                best[right].rows, best[right].rowBytes,
                                estRows, predCount, false)
                  .score(options.weights);
          const double hashLeft =
              costModel
                  .estimateJoin(ctx, PhysicalKind::HashJoin,
                                best[left].rows, best[left].rowBytes,
                                best[right].rows, best[right].rowBytes,
                                estRows, predCount, true)
                  .score(options.weights);
          if (hashLeft < hashRight) {
            chosenBuildLeft = true;
            selfCost = hashLeft;
          } else {
            chosenBuildLeft = false;
            selfCost = hashRight;
          }
          if (best[left].rows * best[right].rows <= 2500.0) {
            const double nlj =
                costModel
                    .estimateJoin(ctx, PhysicalKind::NestedLoopJoin,
                                  best[left].rows, best[left].rowBytes,
                                  best[right].rows, best[right].rowBytes,
                                  estRows, predCount, false)
                    .score(options.weights);
            if (nlj < selfCost) {
              chosenKind = PhysicalKind::NestedLoopJoin;
              chosenBuildLeft = false;
              selfCost = nlj;
            }
          }
        }

        DpChoice cand;
        cand.available = true;
        cand.leftMask = left;
        cand.rightMask = right;
        cand.rows = estRows;
        cand.rowBytes = best[left].rowBytes + best[right].rowBytes;
        cand.selfCost = bounded(selfCost);
        cand.totalCost = bounded(best[left].totalCost + best[right].totalCost + cand.selfCost);
        cand.stepCartesian = isCart;
        cand.cartesianCount = best[left].cartesianCount + best[right].cartesianCount + (isCart ? 1u : 0u);
        cand.physicalJoin = chosenKind;
        cand.buildLeft = chosenBuildLeft;

        if (!current.available ||
            std::tie(cand.cartesianCount, cand.totalCost) <
                std::tie(current.cartesianCount, current.totalCost)) {
          current = cand;
        }
      };

      // First pass: DPccp connected-subset splits (avoids Cartesian products).
      if (subsetConnected) {
        for (JoinMask left = static_cast<JoinMask>((subset - 1u) & subset);
             left != 0;
             left = static_cast<JoinMask>((left - 1u) & subset)) {
          const JoinMask right = static_cast<JoinMask>(subset ^ left);
          if (!leftDeep && left > right) continue;
          trySplit(left, right, /*requireConnected=*/true);
        }
      }
      // Fallback (disconnected graph or left-deep chain gap) allowing arbitrary splits.
      if (!current.available) {
        for (JoinMask left = static_cast<JoinMask>((subset - 1u) & subset);
             left != 0;
             left = static_cast<JoinMask>((left - 1u) & subset)) {
          const JoinMask right = static_cast<JoinMask>(subset ^ left);
          if (!leftDeep && left > right) continue;
          trySplit(left, right, /*requireConnected=*/false);
        }
      }
    }
  }

  const JoinMask full = static_cast<JoinMask>(states - 1u);
  if (!best[full].available) return plan;

  plan.root = buildDpTree(full, best, relations, plan);
  plan.totalCost = best[full].totalCost;
  plan.estimatedRows = best[full].rows;
  plan.cartesianCount = best[full].cartesianCount;
  return plan;
}
} // namespace quesail::sql::optimizer
