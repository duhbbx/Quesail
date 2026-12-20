// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/optimizer/optimizer.hpp"
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace quesail::sql::optimizer {

struct RexNullTest {
  RexId argument = 0;
  bool testsNull = true;
};

std::optional<ColumnRef> rexResolveColumn(
    const RexArena &arena, RexId id, const std::vector<ColumnRef> &inputs);

std::vector<ColumnRef> rexReferencedColumns(
    const RexArena &arena, RexId id, const std::vector<ColumnRef> &inputs,
    std::size_t maxDepth = 48);

std::optional<std::int64_t> rexExactIntegerLiteral(
    const RexArena &arena, RexId id);

std::optional<RexNullTest> rexScalarNullTest(
    const RexArena &arena, RexId id);

std::optional<std::pair<ColumnRef, ColumnRef>> rexEqualityColumns(
    const LogicalPlan &plan, RexId id,
    const std::vector<ColumnRef> &leftInputs,
    const std::vector<ColumnRef> &rightInputs,
    bool requireExactSignedInt = false);

std::optional<std::pair<ColumnRef, ColumnRef>> rexNullSafeEqualityColumns(
    const LogicalPlan &plan, RexId id,
    const std::vector<ColumnRef> &leftInputs,
    const std::vector<ColumnRef> &rightInputs);

bool rexIsMovable(const RexArena &arena, RexId id, std::size_t maxDepth = 48);

// 3-valued logic check: returns true if evaluating `id` with input `inputOrdinal`
// set to NULL guarantees the predicate cannot evaluate to TRUE (returns FALSE or UNKNOWN).
bool rexIsNullRejecting(
    const RexArena &arena, RexId id, std::size_t inputOrdinal, std::size_t maxDepth = 32);

// Evaluates a constant boolean Rex expression: 1 = TRUE, 0 = FALSE, -1 = UNKNOWN.
std::optional<int> rexEvaluateConstantTruth(
    const RexArena &arena, RexId id, const RexSimplifyContext &ctx = {});

// Idempotent pass ensuring every RelNode with predicates/keys/groupingSets has
// matching rexPredicates/rexKeys/rexGroupingSets populated in plan.rex.
std::size_t syncMissingRexOnPlan(LogicalPlan &plan, std::size_t maxNodes = 65536);

// Pure-Rex helpers replacing legacy ModelExpression/ExpressionRef inspections.
bool rexFlattenConjuncts(const RexArena &arena, RexId id,
                         std::vector<RexId> &out, std::size_t maxTerms = 16);

bool rexScalarTypeValid(const LogicalPlan &plan, RexId id);

bool rexCollectInputOrdinals(const RexArena &arena, RexId id,
                             std::vector<std::size_t> &out,
                             std::size_t maxDepth = 32);

RexId rexRemapInputRefs(RexArena &arena, RexId id,
                        const std::vector<RexId> &substitutions,
                        std::size_t maxDepth = 32);

struct RexNullFacts {
  std::vector<ColumnRef> nonNull;
  std::vector<ColumnRef> isNull;
  bool impossible = false;
};

// Collects guaranteed non-null / is-null / contradiction facts from a pure-Rex predicate.
RexNullFacts rexExtractNullFacts(const RexArena &arena, RexId id,
                                 const std::vector<ColumnRef> &inputs,
                                 std::size_t maxDepth = 32);

// Validates ON equality predicates for outer-join simplification using Rex IR.
bool rexAllSignedIntEquiJoin(const LogicalPlan &plan, const RelNode &join,
                             const RelNode &left, const RelNode &right);

// Computes (rejectsNullLeft, rejectsNullRight) for non-PG IS [NOT] NULL predicates via Rex IR.
bool rexOuterJoinNullRejection(const LogicalPlan &plan, const RelNode &filter,
                               const RelNode &join, const RelNode &left, const RelNode &right,
                               bool &rejectsNullLeft, bool &rejectsNullRight);

} // namespace quesail::sql::optimizer
