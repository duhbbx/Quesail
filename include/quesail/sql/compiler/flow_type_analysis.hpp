// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/model_ir.hpp"
#include <cstddef>
#include <string>
#include <vector>

namespace quesail::sql::compiler {

struct NarrowedColumnKey {
  std::size_t table = 0;
  std::size_t column = 0;
  bool operator==(const NarrowedColumnKey &o) const noexcept {
    return table == o.table && column == o.column;
  }
};

struct FlowNullabilityResult {
  std::vector<NarrowedColumnKey> provenNonNullColumns;
  std::vector<Nullability> narrowedProjectionNullability;

  bool isProvenNonNull(std::size_t table, std::size_t column) const noexcept {
    for (const auto &k : provenNonNullColumns) {
      if (k.table == table && k.column == column) return true;
    }
    return false;
  }
};

struct ExpectedExprType {
  ExprId exprId = 0;
  SqlType expectedType;
  std::string reason;
};

/**
 * Flow-sensitive 3VL nullability narrowing over WHERE and INNER JOIN ON
 * conjuncts. Proves columns non-null after IS NOT NULL, NOT (x IS NULL),
 * strict comparisons, IN, BETWEEN, and LIKE, then narrows matching projections.
 */
FlowNullabilityResult analyzeFlowNullability(const ModelProgram &program,
                                             std::size_t queryIndex = 0);

/**
 * Top-down bidirectional expected-type inference over comparisons, CASE arms,
 * and FunctionSignatureRegistry calls for parameters and NULL placeholders.
 */
std::vector<ExpectedExprType> inferBidirectionalExpectedTypes(
    const ModelProgram &program,
    std::size_t queryIndex = 0);

} // namespace quesail::sql::compiler
