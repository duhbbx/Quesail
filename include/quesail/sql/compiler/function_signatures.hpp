// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_spec.hpp"
#include "quesail/sql/compiler/types.hpp"
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

enum class ReturnTypeRule {
  Any,
  FirstArg,
  CommonArg,
  FirstNonNullArg,
  Integer,
  Decimal,
  Floating,
  String,
  Boolean,
  Date,
  Time,
  Timestamp,
  Binary
};

enum class NullPropagation {
  PropagatesAnyNull,
  NonNullIfAnyArgNonNull,
  NeverNull,
  AlwaysNullable,
  Custom
};

using DialectFamilyMask = std::uint32_t;
inline constexpr DialectFamilyMask kAllDialectFamilies = 0xFFFFFFFFu;

constexpr DialectFamilyMask dialectFamilyBit(DialectFamily family) noexcept {
  return 1u << static_cast<std::uint32_t>(family);
}

struct FunctionParamInfo {
  const char *name = "";
  const char *type = "";
  const char *doc = "";
  bool optional = false;
  bool variadic = false;
};

/**
 * Single declarative source of truth for SQL built-in function signatures,
 * return-type rules, null propagation contracts, dialect-family availability,
 * and cross-dialect canonical names.
 */
struct FunctionSignatureEntry {
  std::string_view name;                    // Uppercase name (e.g. "COALESCE", "NVL")
  std::string_view canonicalFunction;       // Canonical cross-dialect target (e.g. "COALESCE")
  DialectFamilyMask families = kAllDialectFamilies;
  int minArgs = 0;
  int maxArgs = -1;                         // -1 = variadic
  ReturnTypeRule returnRule = ReturnTypeRule::Any;
  NullPropagation nullPropagation = NullPropagation::Custom;
  std::string_view returnTypeLabel;         // Display label for IDE signature help
  std::string_view documentation;
  std::vector<FunctionParamInfo> params;
};

const std::vector<FunctionSignatureEntry> &allFunctionSignatures();

const FunctionSignatureEntry *findFunctionSignature(
    std::string_view upperName,
    DialectFamily family = DialectFamily::Other);

std::vector<const FunctionSignatureEntry *> findFunctionSignatures(
    std::string_view upperName);

std::string_view canonicalFunctionName(std::string_view upperName);

std::optional<std::string_view> preferredFunctionNameForFamily(
    std::string_view canonicalUpper,
    DialectFamily targetFamily);

/**
 * Declarative call-type evaluator driven by ReturnTypeRule, NullPropagation,
 * and minArgs/maxArgs bounds from the shared FunctionSignatureEntry registry.
 * Returns std::nullopt when the function is unknown or arity mismatches.
 */
std::optional<SqlType> inferCallTypeFromRegistry(
    std::string_view upperName,
    DialectFamily family,
    const std::vector<SqlType> &argTypes);

} // namespace quesail::sql::compiler
