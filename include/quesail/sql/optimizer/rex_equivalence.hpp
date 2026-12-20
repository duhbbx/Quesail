// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/optimizer/rex.hpp"
#include <cstddef>
#include <unordered_map>
#include <utility>
#include <vector>

namespace quesail::sql::optimizer {

struct RexEquivalenceResult {
  bool contradiction = false;
  std::vector<RexId> derivedPredicates;
  std::unordered_map<std::size_t, RexId> constantBindings;
};

/**
 * Union-Find equivalence class solver over Rex InputRefs and scalar literals.
 * Captures `colA = colB`, `colA = lit`, and propagates equality bindings and
 * inequality bounds (`<`, `<=`, `>`, `>=`) across equivalent columns.
 */
class RexEquivalenceSet {
public:
  explicit RexEquivalenceSet(RexArena &arena, const RexSimplifyContext &ctx);

  void addConjunct(RexId id);
  bool hasContradiction() const { return contradiction_; }

  std::size_t findRoot(std::size_t ord);
  std::vector<std::size_t> classMembers(std::size_t ord);
  RexEquivalenceResult finalizeResult();

private:
  RexArena &arena_;
  const RexSimplifyContext &ctx_;
  bool contradiction_ = false;
  std::unordered_map<std::size_t, std::size_t> parent_;
  std::unordered_map<std::size_t, RexId> rootConst_;
  struct BoundEntry {
    std::size_t srcOrdinal = 0;
    std::string op;
    RexId litId = 0;
  };
  std::vector<BoundEntry> bounds_;
  std::vector<RexId> existingConjuncts_;

  void ensureOrdinal(std::size_t ord);
  void unite(std::size_t a, std::size_t b);
  bool literalsEqual(RexId a, RexId b) const;
  bool alreadyContains(RexId candidate) const;
};

RexEquivalenceResult deriveEquivalentPredicates(RexArena &arena,
                                                const std::vector<RexId> &conjuncts,
                                                const RexSimplifyContext &ctx);

/**
 * Extracts and rebases single-side predicates (including derived ones) from
 * a Join's conjuncts into {leftPushable, rightPushable} for Filter pushdown.
 */
std::pair<std::vector<RexId>, std::vector<RexId>> extractPushableJoinPredicates(
    RexArena &arena, const std::vector<RexId> &conjuncts, std::size_t leftOutputCount,
    const RexSimplifyContext &ctx);

} // namespace quesail::sql::optimizer
