// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/optimizer/dialect_policy.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/rex_egraph.hpp"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace quesail::sql::optimizer {

struct RelEGraphLimits {
  std::size_t maxIterations = 6;
  std::size_t maxENodes = 1024;
  std::size_t maxEClasses = 512;
};

struct RelEGraphStats {
  std::size_t iterations = 0;
  std::size_t eClasses = 0;
  std::size_t eNodes = 0;
  std::size_t unionsApplied = 0;
  bool saturated = false;
};

struct RelClassData {
  std::size_t outputArity = 0;
  std::vector<bool> nonNullOutputs;
  std::vector<std::size_t> uniqueKeyOrdinals;
  bool isDistinct = false;
  std::unordered_set<std::string> referencedTables;
};

struct RelENode {
  RelKind kind = RelKind::Values;
  compiler::JoinKind join = compiler::JoinKind::Inner;
  compiler::SetKind setKind = compiler::SetKind::Union;
  bool distinct = false;
  std::string tableKey;
  std::optional<std::size_t> tableIndex;
  compiler::QueryId query = 0;
  std::vector<RexId> predicates;
  std::vector<RexId> keys;
  std::vector<ColumnRef> outputs;
  std::vector<EClassId> children;
  bool isDistinctAggregate = false;
  std::uint32_t sourceRelId = 0;

  bool operator==(const RelENode &o) const noexcept;
};

struct RelENodeHash {
  std::size_t operator()(const RelENode &n) const noexcept;
};

struct RelDialectCostModel {
  double scanCost = 10.0;
  double filterCost = 3.0;
  double projectCost = 1.0;
  double innerJoinCost = 12.0;
  double crossJoinCost = 20.0;
  double leftJoinCost = 15.0;
  double rightJoinCost = 15.0;
  double fullJoinCost = 25.0;
  double aggregateCost = 18.0;
  double distinctCost = 16.0;
  double setOperationCost = 14.0;
  double otherCost = 50.0;

  static RelDialectCostModel forDialect(compiler::DialectProfile target);
};

/**
 * Bounded Egglog-inspired Relational E-Graph over LogicalPlan.
 * Encodes sound relational algebraic equivalences (join commutativity &
 * associativity, RIGHT/LEFT normalization, filter split/merge/pushdown,
 * NULL-rejecting outer-to-inner strengthening, redundant DISTINCT elimination,
 * and identity/composed projection simplification) with a monotonic semantic
 * analysis lattice and dialect-aware cost extraction.
 */
class RelEGraph {
public:
  RelEGraph();

  EClassId addPlan(const LogicalPlan &plan,
                   RelId root,
                   const compiler::CatalogSnapshot *catalog = nullptr);
  EClassId addNode(RelENode node);
  EClassId find(EClassId id) const;
  EClassId merge(EClassId a, EClassId b);
  void rebuild();
  RelEGraphStats saturate(const RelEGraphLimits &limits = {});
  bool areEquivalent(EClassId a, EClassId b) const;

  const RelClassData &classData(EClassId id) const;
  const RexArena &rexArena() const noexcept { return rex_; }
  RexArena &mutableRexArena() noexcept { return rex_; }
  std::size_t rawClassCount() const noexcept { return classes_.size(); }
  const std::vector<RelENode> &classNodes(EClassId id) const {
    return classes_[find(id)].nodes;
  }
  double evaluateNodeCost(const RelENode &n,
                          const RelDialectCostModel &model) const {
    return nodeCost(n, model);
  }
  bool canExtractNode(const RelENode &n) const {
    return nodeSupportsExtraction(n);
  }
  std::size_t eClassCount() const;
  std::size_t eNodeCount() const noexcept { return memo_.size(); }

  LogicalPlan extractBestPlan(EClassId root,
                              const LogicalPlan &basePlan,
                              compiler::DialectProfile target,
                              const RelDialectCostModel *customCost = nullptr) const;

  // Exposed for verification & downstream passes: returns true iff expr
  // provably evaluates to FALSE or UNKNOWN whenever every column ordinal
  // satisfying isRightOrdinal(ord) is NULL.
  static bool isNullRejectingOn(const RexArena &arena,
                                RexId expr,
                                const std::vector<bool> &targetOrdinals,
                                std::size_t depth = 0);

private:
  struct EClass {
    std::vector<RelENode> nodes;
    std::vector<std::pair<RelENode, EClassId>> parents;
    RelClassData data;
  };

  RelENode canonicalize(const RelENode &n) const;
  RelClassData computeNodeData(const RelENode &n) const;
  bool mergeClassData(RelClassData &dst, const RelClassData &src);
  double nodeCost(const RelENode &n, const RelDialectCostModel &model) const;

  RexId importRex(const LogicalPlan &plan,
                  RexId id,
                  const std::vector<ColumnRef> &childOutputs,
                  std::size_t depth = 0);
  RexId canonicalizeRex(RexId id);
  RexId remapRexOrdinals(RexId id, const std::vector<std::size_t> &mapping,
                         std::size_t depth = 0);
  RexId substituteRexInputs(RexId id, const std::vector<RexId> &replacements,
                            std::size_t depth = 0);
  RexId shiftRexOrdinals(RexId id, std::int64_t delta, std::size_t depth = 0);
  void collectRexOrdinals(RexId id, std::unordered_set<std::size_t> &out,
                          std::size_t depth = 0) const;
  void splitConjuncts(RexId id, std::vector<RexId> &out, std::size_t depth = 0) const;
  std::vector<RexId> buildSwapProjection(std::size_t leftArity, std::size_t rightArity);
  bool isIdentityProjection(const RelENode &proj, std::size_t childArity) const;
  bool rexAllPure(RexId id, std::size_t depth = 0) const;
  bool rexContainsAggregate(RexId id, std::size_t depth = 0) const;
  RexId exportRex(RexId id, RexArena &outArena,
                  const std::vector<ColumnRef> &childOutputs,
                  std::unordered_map<RexId, RexId> &cache,
                  std::size_t depth = 0) const;
  bool nodeSupportsExtraction(const RelENode &n) const;

  EClassId addPlanRecursive(const LogicalPlan &plan,
                            RelId relId,
                            const compiler::CatalogSnapshot *catalog,
                            std::unordered_map<RelId, EClassId> &visited,
                            std::size_t depth);

  RexArena rex_;
  std::vector<EClassId> parent_;
  std::vector<EClass> classes_;
  std::unordered_map<RelENode, EClassId, RelENodeHash> memo_;
  std::vector<EClassId> worklist_;
  std::size_t unionsApplied_ = 0;
  std::unordered_map<RexId, RexId> canonCache_;
};

bool arePlansEquivalentInRelEGraph(const LogicalPlan &a,
                                   const LogicalPlan &b,
                                   const compiler::CatalogSnapshot *catalog = nullptr,
                                   const RelEGraphLimits &limits = {},
                                   std::string *summaryOut = nullptr);

} // namespace quesail::sql::optimizer
