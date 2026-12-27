// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/optimizer/optimizer.hpp"
#include <string>

namespace quesail::sql::optimizer {

enum class USemiringStatus {
  ProvenEquivalent,
  ProvenNotEquivalent,
  Unknown
};

struct USemiringVerdict {
  USemiringStatus status = USemiringStatus::Unknown;
  std::string proofSummary;
  std::string divergenceReason;

  bool provenEquivalent() const noexcept {
    return status == USemiringStatus::ProvenEquivalent;
  }
  bool provenNotEquivalent() const noexcept {
    return status == USemiringStatus::ProvenNotEquivalent;
  }
};

/**
 * Sound algebraic U-Semiring equivalence verifier for the SPJ + Filter +
 * Project + Distinct + Union/UnionAll fragment of LogicalPlan.
 * Checks scan multiset bijection (alpha-renaming for <= 6 tables), bag vs set
 * squashing (UNION vs UNION ALL / DISTINCT), 3VL predicate equivalence via
 * RexEGraph, NULL-safe self-equality (`x = x` -> `x IS NOT NULL` unless proven
 * NOT NULL via CatalogSnapshot), and output projection equivalence modulo
 * equijoin equivalence classes.
 */
USemiringVerdict verifyUSemiringEquivalence(
    const LogicalPlan &lhs,
    const LogicalPlan &rhs,
    const compiler::CatalogSnapshot *catalog = nullptr);

const char *uSemiringStatusName(USemiringStatus status) noexcept;

} // namespace quesail::sql::optimizer
