// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/source.hpp"
#include "quesail/sql/compiler/types.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>
#include "quesail/sql/compiler/dialect_kind.hpp"
#include <optional>
#include <vector>

namespace quesail::sql::compiler {

using ParserSymId = std::uint32_t;
inline constexpr ParserSymId kDynamicParserSymId = 0U;

/**
 * Zero-allocation ASCII case-insensitive equality against an uppercase literal.
 */
bool asciiEqualUpperSpan(std::string_view raw, std::string_view upperExpected) noexcept;

/**
 * O(1) static symbol ID lookup for exact uppercase SQL keywords or punctuation
 * symbols. Returns kDynamicParserSymId (0) if not in the hot keyword/symbol table.
 */
ParserSymId lookupStaticParserSymbol(std::string_view exactUpperOrSymbol) noexcept;

/**
 * Zero-allocation O(1) static symbol ID lookup for raw (mixed-case) SQL word or
 * symbol tokens. Uses a fixed stack buffer for ASCII uppercasing.
 */
ParserSymId lookupFoldedParserSymbol(std::string_view rawTokenText) noexcept;

/**
 * Precomputed SoA side-table aligned 1:1 with Parser::tokens_.
 * Turns hot Parser::at("SELECT") / Parser::unreservedNameAhead() checks into
 * single O(1) integer comparisons with zero heap allocations.
 */
struct ParserTokenIndex {
  std::vector<std::uint8_t> kinds;
  std::vector<std::uint16_t> lengths;
  std::vector<ParserSymId> symbolIds;
  std::vector<std::uint8_t> reservedFlags;
  std::optional<Dialect> dialect_;

  void clear() noexcept;
  void build(const std::vector<Token> &tokens, std::optional<Dialect> dialect = std::nullopt);
  void updateToken(std::size_t idx, const Token &tok);
  std::size_t size() const noexcept { return symbolIds.size(); }

  inline bool matchesAt(std::size_t idx,
                        const Token &tok,
                        std::string_view expected) const noexcept {
    if (idx >= symbolIds.size()) return false;
    const std::size_t expLen = expected.size();
    if (static_cast<std::size_t>(lengths[idx]) != expLen) return false;
    const std::uint8_t k = kinds[idx];
    if (k != static_cast<std::uint8_t>(TokenKind::Word) &&
        k != static_cast<std::uint8_t>(TokenKind::Symbol)) {
      return false;
    }
    const ParserSymId q = lookupStaticParserSymbol(expected);
    if (q != kDynamicParserSymId) {
      return symbolIds[idx] == q;
    }
    return k == static_cast<std::uint8_t>(TokenKind::Word)
               ? asciiEqualUpperSpan(tok.value, expected)
               : (tok.value == expected);
  }

  inline bool isReserved(std::size_t idx) const noexcept {
    return idx < reservedFlags.size() && reservedFlags[idx] != 0U;
  }
};

} // namespace quesail::sql::compiler
