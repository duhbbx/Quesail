// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_kind.hpp"
#include <cstdint>
#include <string_view>

namespace quesail::sql::compiler {

/**
 * PostgreSQL-style 4-tier contextual keyword classification.
 */
enum class KeywordTier : std::uint8_t {
  Unreserved = 0,
  ColNameKeyword = 1,
  TypeFuncNameKeyword = 2,
  Reserved = 3,
};

struct DialectKeywordEntry {
  std::string_view word;
  KeywordTier baseTier;
  std::uint32_t familyReservedMask;
  std::uint32_t familyUnreservedMask;
};

/**
 * Classifies an uppercase ASCII SQL word into its contextual keyword tier for
 * the given dialect. Uses a compile-time sorted constexpr table (O(log n),
 * zero heap allocation).
 */
KeywordTier classifyDialectKeyword(Dialect dialect, std::string_view upper) noexcept;

/**
 * Returns true if the uppercase ASCII word is in the core cross-dialect
 * reserved keyword table used by the main Parser.
 */
bool isCoreReservedKeyword(std::string_view upper) noexcept;

/**
 * Returns true if the uppercase ASCII word is parser-reserved in the given
 * dialect (core reserved keyword unless exempted by familyUnreservedMask).
 */
bool dialectKeywordIsReserved(Dialect dialect, std::string_view upper) noexcept;

/**
 * Returns true if a keyword must be delimited when used as an identifier in
 * the specified dialect's table-driven classification (excluding session/time
 * pseudo-functions handled separately by the parser).
 */
bool keywordNeedsDelimiterInDialect(Dialect dialect, std::string_view upper) noexcept;

} // namespace quesail::sql::compiler
