// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/optimizer/interpreter.hpp"
#include "quesail/sql/compiler/language_options.hpp"
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {

enum class EquivalenceStatus {
  Equivalent,
  NotEquivalent,
  Unsupported,
  CompileError,
  ResourceLimit
};

enum class EquivalenceProofMethod {
  None,
  USemiringAlgebraic,
  RelEGraphSaturation,
  WitnessDifferential
};

struct EquivalenceCounterexample {
  std::string reason;
  std::size_t rowIndex = 0;
  std::string expectedRow;
  std::string actualRow;
  std::string witnessSummary;
};

struct EquivalenceOptions {
  std::size_t rowsPerTable = 12;
  bool orderSensitive = false; // Automatically true if either outer query has ORDER BY.
  bool oracleEmptyStringIsNull = false;
  bool enableAlgebraicFastPath = true;
  InterpreterLimits limits{};
  compiler::LanguageOptions sourceOptions{};
  compiler::LanguageOptions targetOptions{};
  compiler::NameResolutionContext names{};
};

struct EquivalenceVerdict {
  EquivalenceStatus status = EquivalenceStatus::Unsupported;
  EquivalenceProofMethod proofMethod = EquivalenceProofMethod::None;
  std::string proofSummary;
  std::string conditionalEquivalenceHint;
  std::size_t witnessRowCount = 0;
  std::size_t originalRowCount = 0;
  std::size_t rewrittenRowCount = 0;
  std::optional<EquivalenceCounterexample> counterexample;
  std::vector<compiler::Diagnostic> diagnostics;

  bool equivalent() const noexcept { return status == EquivalenceStatus::Equivalent; }
};

/**
 * Differential SQL equivalence verifier powered by Quesail's local in-memory
 * interpreter. Synthesizes deterministic edge-case witness rows (NULL, '', 0,
 * negative numbers, duplicates, overlapping & unmatched join keys) and compares
 * multiset (or ordered) query output between originalSql and rewrittenSql.
 */
EquivalenceVerdict verifySqlEquivalence(
    compiler::Dialect sourceDialect,
    std::string_view originalSql,
    compiler::Dialect targetDialect,
    std::string_view rewrittenSql,
    const compiler::CatalogSnapshot *catalog = nullptr,
    const EquivalenceOptions &options = {});

const char *equivalenceStatusName(EquivalenceStatus status) noexcept;
const char *equivalenceProofMethodName(EquivalenceProofMethod method) noexcept;

} // namespace quesail::sql::optimizer
