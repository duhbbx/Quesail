// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/optimizer/rex.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace quesail::sql::optimizer {

struct NumericLit {
  bool isInt = false;
  std::int64_t intVal = 0;
  double doubleVal = 0.0;
};

RexId makeIntNode(RexArena &arena, std::int64_t value, compiler::TypeId sqlType = 0,
                  compiler::SourceRange origin = {});
RexId makeBinaryNode(RexArena &arena, std::string op, RexId lhs, RexId rhs,
                     compiler::TypeId sqlType = 0, compiler::SourceRange origin = {});
bool extractNumericLiteral(const RexArena &arena, RexId id, NumericLit &out);

struct ConjunctAlgebraResult {
  std::vector<RexId> conjuncts;
  bool contradiction = false;
  bool tautology = false;
  std::size_t removedRedundantCount = 0;
  std::size_t narrowedInListCount = 0;
  std::size_t simplifiedCastCount = 0;
  bool changed = false;
};

// Eliminates idempotent/redundant CAST wrappers and folds constant CASTs.
RexId simplifyCastAlgebra(RexArena &arena, RexId id, const RexSimplifyContext &ctx,
                          std::size_t *simplifiedCasts = nullptr,
                          std::size_t depth = 0);

// Applies 3-valued NULL propagation, NOT comparison pushdown, and pure reflexive rules.
RexId simplifyThreeValuedLogic(RexArena &arena, RexId id, const RexSimplifyContext &ctx,
                               std::size_t depth = 0);

// Cross-conjunct interval, equality, IN-set, and nullability algebraic solver.
ConjunctAlgebraResult simplifyConjunctsAlgebra(RexArena &arena,
                                               const std::vector<RexId> &rawConjuncts,
                                               const RexSimplifyContext &ctx,
                                               bool runInnerSimplify = true,
                                               bool normalizeIntegerStrictBounds = false);

// Cross-disjunct tautology, interval absorption, and equality-to-IN collapsing.
RexId simplifyDisjunctsAlgebra(RexArena &arena,
                               const std::vector<RexId> &rawDisjuncts,
                               const RexSimplifyContext &ctx,
                               bool runInnerSimplify = true);

} // namespace quesail::sql::optimizer
