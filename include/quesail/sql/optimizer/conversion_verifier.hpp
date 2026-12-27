// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/optimizer/equivalence_verifier.hpp"
#include <cstddef>
#include <vector>

namespace quesail::sql::optimizer {

struct VerifiedConversionResult {
  compiler::ConversionResult conversion;
  std::vector<EquivalenceVerdict> statementVerdicts;
  std::size_t verifiedEquivalent = 0;
  std::size_t verifiedNotEquivalent = 0;
  std::size_t verifiedSkipped = 0;

  bool allVerifiedEquivalent() const noexcept {
    return conversion.ok() && verifiedNotEquivalent == 0 && verifiedEquivalent > 0;
  }
};

VerifiedConversionResult convertAndVerifySql(
    compiler::Dialect source,
    compiler::Dialect target,
    std::string text,
    compiler::ConversionOptions convOptions = {},
    EquivalenceOptions eqOptions = {});

} // namespace quesail::sql::optimizer
