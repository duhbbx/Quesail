// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_kind.hpp"
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {

/**
 * Capability flags governing high-level SQL syntactic sugar lowering and
 * lifting across dialect profiles. Derived strictly from the built-in dialect
 * manifest and orthogonal trait structs.
 */
struct TargetSugarCapabilities {
  bool supportsQualify = false;
  bool supportsConnectBy = false;
  bool supportsRecursiveCte = false;
  bool supportsPivotUnpivot = false;
  bool supportsLateral = false;
  bool supportsApply = false;
  bool supportsDistinctOn = false;
  bool supportsArrayJoin = false;
  bool supportsUnnest = false;
};

TargetSugarCapabilities targetSugarCapabilities(compiler::DialectProfile profile);

enum class SugarTransformKind {
  LowerQualifyToWindowFilter,
  LiftWindowFilterToQualify,
  LowerConnectByToRecursiveCte,
  LowerPivotToConditionalAgg,
  LowerUnpivotToUnionAll,
  LowerLateralToApply,
  LowerApplyToLateral,
  LowerDistinctOnToRowNumber,
  LiftRowNumberToDistinctOn,
  LowerArrayJoinToUnnest,
  LiftUnnestToArrayJoin,
};

const char *sugarTransformKindName(SugarTransformKind kind) noexcept;

struct ProgressiveConversionResult {
  bool changed = false;
  bool validated = false;
  std::string sql;
  std::vector<SugarTransformKind> appliedTransforms;
  std::vector<std::string> notes;
};

/**
 * Token-aware bidirectional lowering and lifting pass for high-level SQL
 * syntactic sugar:
 *   1. QUALIFY <-> window-filter subquery
 *   2. CONNECT BY [START WITH] PRIOR ... -> WITH [RECURSIVE] CTE
 *   3. PIVOT -> conditional aggregation, UNPIVOT -> UNION ALL
 *   4. LATERAL <-> CROSS APPLY / OUTER APPLY
 *   5. DISTINCT ON (...) <-> ROW_NUMBER() OVER (...) = 1
 *   6. ARRAY JOIN <-> CROSS/LEFT JOIN UNNEST(...)
 *
 * Uses lexer_bridge::lexForClient so string literals, comments, quoted
 * identifiers, and nested parentheses are preserved without regex rewriting.
 */
ProgressiveConversionResult applyProgressiveLoweringAndLifting(
    compiler::DialectProfile source,
    compiler::DialectProfile target,
    std::string_view sql);

} // namespace quesail::sql::optimizer
