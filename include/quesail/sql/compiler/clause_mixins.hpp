// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect.hpp"
#include <cstdint>

namespace quesail::sql::compiler {

/**
 * Orthogonal cross-family SQL clause mixins composed via Feature Bitset
 * instead of fragile single-inheritance duplication.
 */
enum class ClauseMixinBit : std::uint32_t {
  None          = 0,
  Qualify       = 1u << 0,
  Prewhere      = 1u << 1,
  ConnectBy     = 1u << 2,
  JsonTable     = 1u << 3,
  Pivot         = 1u << 4,
  WindowExclude = 1u << 5,
  Returning     = 1u << 6,
  Merge         = 1u << 7,
};

struct ClauseMixinPolicy {
  // Qualify
  bool qualifyBeforeWindow = false;
  bool qualifyStarRocksFilter = false;
  // JsonTable
  bool jsonTablePostgresForm = false;
  bool jsonTableSelectOnly = false;
  // Pivot / Unpivot
  bool pivotOracleStyle = false;
  bool pivotCalciteStyle = false;
  bool pivotSqlServerStyle = false;
  bool pivotMultiAggregate = false;
  bool pivotRequireOutputAlias = false;
  bool unpivotRequireOutputAlias = false;
  // Returning / Output
  bool returningInto = false;
  bool returningNothing = false;
  bool outputClause = false;
  // Merge
  bool mergeWhenNotMatchedBySource = false;
  bool mergeReturningClause = false;
};

struct ClauseMixinSpec {
  std::uint32_t enabledMask = 0;
  ClauseMixinPolicy policy{};

  constexpr bool supports(ClauseMixinBit bit) const noexcept {
    return (enabledMask & static_cast<std::uint32_t>(bit)) != 0u;
  }
};

/**
 * Computes the declarative Clause Mixin composition spec for any DialectProfile.
 * When options is provided, session-gated forms (e.g. Calcite PIVOT) are applied.
 */
ClauseMixinSpec clauseMixinSpecFor(DialectProfile profile,
                                   const LanguageOptions *options = nullptr) noexcept;

} // namespace quesail::sql::compiler
