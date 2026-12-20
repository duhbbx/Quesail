// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "quesail/sql/compiler/model_ir.hpp"

namespace quesail::sql::compiler {
inline bool oracleNullFunctionName(DialectProfile profile, std::string_view name) {
  return profile.dialect == Dialect::Oracle &&
         (profile.extension == SqlExtension::None || profile.extension == SqlExtension::Dameng) &&
         (name == "NULLIF" || name == "COALESCE");
}

// Restrict reasoning about values to exact signed literals and bare NULLs.
// Missing proof and a proven SQL NULL are different outcomes.
struct LiteralNullResult {
  std::optional<std::int64_t> value;
};
std::optional<LiteralNullResult> oracleLiteralNullResult(DialectProfile, const ModelStatement &,
                                                         const ModelExpression &);
} // namespace quesail::sql::compiler
