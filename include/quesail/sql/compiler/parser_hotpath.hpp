// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_kind.hpp"
#include "quesail/sql/compiler/speculative_fork.hpp"

#include <cstddef>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

struct ParserHotpathSummary {
  std::size_t tokenCount = 0;
  std::size_t soaBytes = 0;
  std::size_t estimatedAosBytes = 0;
  std::size_t internedSymbols = 0;
  std::size_t speculativeProbes = 0;
  std::size_t speculativeMemoHits = 0;
  std::size_t postgresCastHits = 0;
  std::size_t semiStructuredPathHits = 0;
  std::size_t rowVsSubqueryHits = 0;
  std::vector<std::size_t> tsqlBoundaries;
  std::size_t diagnosticCount = 0;
  bool compiledOk = false;
};

/**
 * Runs the v16 hot-path pipeline over raw SQL:
 *   1. SoA Token Stream + String Interner footprint measurement
 *   2. Bounded memoized SpeculativeForkEngine probes (T-SQL boundaries,
 *      PostgreSQL ::type casts, semi-structured path chains, row vs subquery)
 *   3. Full compilation via compileSql for end-to-end diagnostic verification
 */
ParserHotpathSummary analyzeWithHotpath(Dialect dialect, std::string_view sql);

} // namespace quesail::sql::compiler
