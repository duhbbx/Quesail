// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/catalog.hpp"
#include "quesail/sql/optimizer/rel_egraph.hpp"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace quesail::sql::optimizer {

/**
 * Closed/open integer interval lattice element for monotone range propagation.
 * `empty == true` represents bottom (contradiction); disengaged minVal/maxVal
 * represent -inf / +inf respectively.
 */
struct IntervalBound {
  std::optional<std::int64_t> minVal;
  std::optional<std::int64_t> maxVal;
  bool minInclusive = true;
  bool maxInclusive = true;
  bool empty = false;

  bool isContradiction() const noexcept;
  // Intersect this interval with `other` (in-place). Returns true iff changed.
  bool meet(const IntervalBound &other);
  // Convex hull with `other` (in-place). Returns true iff changed.
  bool join(const IntervalBound &other);
  // Returns true iff this interval denotes exactly one integer value.
  bool isExactConstant(std::int64_t &out) const noexcept;
  // Tightens endpoints against `col <> val` if `val` equals a boundary.
  bool excludeValue(std::int64_t val);

  bool operator==(const IntervalBound &o) const noexcept;
};

struct FunctionalDependency {
  std::vector<std::size_t> determinant;
  std::size_t dependent = 0;

  bool operator==(const FunctionalDependency &o) const noexcept;
};

/**
 * Union-find equivalence relation over column ordinals with attached constant
 * bindings (Int64 and String). Detects conflicting constants via `contradiction`.
 */
struct ColumnEquivalenceFacts {
  bool contradiction = false;

  bool bindEqual(std::size_t a, std::size_t b);
  bool bindIntConst(std::size_t ord, std::int64_t val);
  bool bindStrConst(std::size_t ord, const std::string &val);
  bool areEqual(std::size_t a, std::size_t b) const;
  std::optional<std::int64_t> findIntConst(std::size_t ord) const;
  std::optional<std::string> findStrConst(std::size_t ord) const;
  bool mergeFrom(const ColumnEquivalenceFacts &other);
  std::vector<std::size_t> knownColumns() const;
  std::vector<std::size_t> equivalentGroup(std::size_t ord) const;

private:
  std::size_t findRootMutable(std::size_t x);
  std::size_t findRootConst(std::size_t x) const;
  void ensureNode(std::size_t x);

  std::unordered_map<std::size_t, std::size_t> parent_;
  std::unordered_map<std::size_t, std::int64_t> intConsts_;
  std::unordered_map<std::size_t, std::string> strConsts_;
};

struct EgglogClassFacts {
  static constexpr std::size_t kMaxTraces = 32;

  std::vector<bool> nonNullOutputs;
  std::unordered_map<std::size_t, IntervalBound> columnRanges;
  ColumnEquivalenceFacts equivalences;
  std::vector<FunctionalDependency> functionalDeps;
  bool isEmpty = false;
  bool isDistinct = false;
  std::unordered_set<std::size_t> redundantGroupByKeys;
  std::vector<std::string> derivedTraces;

  void addTrace(std::string trace);
  bool addFunctionalDep(const FunctionalDependency &fd);
};

struct EgglogLimits {
  std::size_t maxIterations = 8;
  std::size_t maxFacts = 4096;
  std::size_t maxDerivedNodes = 512;
};

struct EgglogFixpointReport {
  std::size_t iterations = 0;
  std::size_t factsDerived = 0;
  std::size_t rewritesTriggered = 0;
  std::size_t emptyClassesDetected = 0;
  std::size_t propagatedPredicates = 0;
  std::size_t redundantDistinctsEliminated = 0;
  std::size_t redundantGroupByKeysDetected = 0;
  std::size_t nullSafeAntiJoinsUnlocked = 0;
  std::size_t coalesceSimplifications = 0;
  bool saturated = false;
  std::vector<std::string> traces;
};

/**
 * Tier-1 Lightweight Egglog Fact/Lattice Engine over RelEGraph.
 *
 * Runs a bounded monotonic semi-naive fixpoint loop that derives:
 *  - non-nullability, unique keys, and functional dependencies from Catalog/RelClassData
 *  - integer interval bounds and column/constant equivalences from predicates
 *  - contradiction / empty-set detection & upward propagation
 *  - bidirectional RexEGraph <-> RelEGraph COALESCE/IFNULL/NVL simplification
 *  - transitive predicate propagation across InnerJoin / Filter
 *  - redundant DISTINCT elimination & redundant GROUP BY key detection via FD closure
 *  - null-safe SemiJoin / AntiJoin unlocking
 */
class EgglogEngine {
public:
  explicit EgglogEngine(RelEGraph &egraph,
                        const compiler::CatalogSnapshot *catalog = nullptr);

  EgglogFixpointReport runFixpoint(EClassId root, const EgglogLimits &limits = {});
  const EgglogClassFacts &factsFor(EClassId id) const;

  static std::unordered_set<std::size_t>
  computeAttributeClosure(const std::vector<std::size_t> &seed,
                          const std::vector<FunctionalDependency> &fds);

private:
  EClassId getOrCreateEmptyValues(std::size_t arity,
                                  const RelENode &templateNode,
                                  std::size_t &derivedNodes,
                                  const EgglogLimits &limits);
  void seedFromEGraphAndCatalog(EgglogFixpointReport &report);
  bool extractPredicateFacts(EClassId classId,
                             const RelENode &node,
                             EgglogClassFacts &facts,
                             EgglogFixpointReport &report,
                             std::size_t &derivedNodes,
                             const EgglogLimits &limits);
  bool propagateEquivalenceFacts(EgglogClassFacts &facts,
                                 EgglogFixpointReport &report,
                                 EClassId classId);
  bool propagateNodeFacts(EClassId classId,
                          const RelENode &node,
                          EgglogFixpointReport &report,
                          std::size_t &derivedNodes,
                          const EgglogLimits &limits);
  bool trySimplifyCoalesceOnNode(EClassId classId,
                                 const RelENode &node,
                                 const std::vector<bool> &knownNonNull,
                                 EgglogFixpointReport &report,
                                 std::size_t &derivedNodes,
                                 const EgglogLimits &limits);
  bool tryPropagateJoinPredicates(EClassId classId,
                                  const RelENode &node,
                                  EgglogFixpointReport &report,
                                  std::size_t &derivedNodes,
                                  const EgglogLimits &limits);
  void checkAggregateAndDistinct(EClassId classId,
                                 const RelENode &node,
                                 EgglogFixpointReport &report,
                                 std::size_t &derivedNodes,
                                 const EgglogLimits &limits);
  void checkNullSafeMembershipJoin(EClassId classId,
                                   const RelENode &node,
                                   EgglogFixpointReport &report);
  void recordClassTrace(EClassId classId,
                        const std::string &msg,
                        EgglogFixpointReport &report);
  EgglogClassFacts &mutableFacts(EClassId id);
  void mergeFactsInto(EClassId dst, EClassId src);
  void syncFactsAfterRebuild();

  RelEGraph &egraph_;
  const compiler::CatalogSnapshot *catalog_ = nullptr;
  std::unordered_map<EClassId, EgglogClassFacts> facts_;
  std::unordered_map<std::size_t, EClassId> emptyValuesByArity_;
  std::unordered_set<EClassId> emptyReported_;
  std::unordered_set<EClassId> distinctElimReported_;
  std::unordered_set<EClassId> nullSafeJoinReported_;
  std::unordered_set<std::string> propagatedPredKeys_;
  std::unordered_set<std::string> coalesceKeys_;
};

} // namespace quesail::sql::optimizer
