// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include <string_view>

namespace quesail::sql::compiler {
struct DialectProfile;
struct ModelExpression;

// A native LNNVL call is a two-valued truth test, not logical NOT.
// Retain the call in the source IR for binding and same-dialect generation.
bool oracleLnnvl(DialectProfile, const ModelExpression &);

// Keep dialect spelling in the syntax tree. The model, converter and planner
// can inspect the same two-valued comparison without treating '=' as total.
enum class NullComparison { None, Same, Different };

constexpr NullComparison nullComparison(std::string_view op) {
  if (op == "IS DISTINCT FROM") return NullComparison::Different;
  if (op == "IS NOT DISTINCT FROM" || op == "NULL_SAFE_EQUAL") return NullComparison::Same;
  return NullComparison::None;
}
} // namespace quesail::sql::compiler
