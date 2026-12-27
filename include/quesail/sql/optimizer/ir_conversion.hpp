// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/optimizer/dialect_policy.hpp"
#include <cstddef>
#include <string>
#include <string_view>

namespace quesail::sql::optimizer {

struct IrQueryConversionOptions {
  compiler::ConversionOptions conversion;
  bool enableAlgebraicSimplification = true;
  bool enableRelEGraphExtraction = false;
  bool fallbackToAstConverter = true;
};

struct IrQueryConversionResult {
  compiler::ConversionResult conversion;
  bool usedIrPipeline = false;
  bool usedRelEGraph = false;
  std::size_t simplifiedPredicates = 0;
  std::size_t selfContainedRexExprs = 0;
  std::string fallbackReason;
};

// Routes single-statement read-only SELECT queries through:
//   Frontend -> Rel/Rex IR (+ optional algebraic simplification) -> Target Dialect Lowering -> Target Validation.
// Falls back seamlessly to compiler::convertSql for DDL, DML, procedural scripts, or unsupported constructs.
IrQueryConversionResult convertQueryViaIr(compiler::DialectProfile source,
                                          compiler::DialectProfile target,
                                          std::string_view sql,
                                          const IrQueryConversionOptions &options = {});

} // namespace quesail::sql::optimizer
