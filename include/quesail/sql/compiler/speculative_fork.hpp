// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_kind.hpp"
#include "quesail/sql/compiler/types.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace quesail::sql::compiler {

enum class SpeculativeForkKind : std::uint8_t {
  TSqlStatementBoundary = 0,
  PostgresTypeCastVsOperator = 1,
  SemiStructuredPathChain = 2,
  RowVsSubqueryParen = 3,
};

struct SpeculativeForkBudget {
  std::size_t maxLookaheadTokens = 64;
  std::size_t maxDepth = 4;
};

struct SpeculativeForkDecision {
  bool matched = false;
  bool budgetExhausted = false;
  bool memoHit = false;
  std::size_t endToken = 0;
  std::size_t tokensInspected = 0;
};

struct SpeculativeForkStats {
  std::size_t probes = 0;
  std::size_t memoHits = 0;
  std::size_t budgetStops = 0;
  std::size_t totalTokensInspected = 0;
};

/**
 * Bounded, memoized speculative disambiguation engine for ambiguous SQL
 * constructs. Guarantees O(n) worst-case probing via per-(cursor, forkKind)
 * memoization and strict lookahead token/depth budgets.
 */
class SpeculativeForkEngine {
public:
  explicit SpeculativeForkEngine(SpeculativeForkBudget budget = {})
      : budget_(budget) {}

  void clear() noexcept;
  const SpeculativeForkStats &stats() const noexcept { return stats_; }

  SpeculativeForkDecision probe(Dialect dialect,
                                const std::vector<Token> &tokens,
                                std::size_t cursor,
                                SpeculativeForkKind kind);

  /**
   * Scans a T-SQL token stream without semicolons and returns starting token
   * indices of implicit statement boundaries (e.g. UPDATE ... SET ... SELECT ...).
   */
  std::vector<std::size_t> findTSqlImplicitBoundaries(const std::vector<Token> &tokens);

private:
  std::uint64_t makeKey(std::size_t cursor, SpeculativeForkKind kind) const noexcept;
  SpeculativeForkDecision runProbeUncached(Dialect dialect,
                                           const std::vector<Token> &tokens,
                                           std::size_t cursor,
                                           SpeculativeForkKind kind);

  SpeculativeForkBudget budget_;
  std::unordered_map<std::uint64_t, SpeculativeForkDecision> memo_;
  SpeculativeForkStats stats_;
};

} // namespace quesail::sql::compiler
