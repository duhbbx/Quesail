// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <cstdint>
#include <string_view>

namespace quesail::sql::compiler {

/**
 * Bitmask anchors for Resilient LL FOLLOW-set error recovery across query clauses.
 */
enum class RecoveryAnchor : std::uint32_t {
  None      = 0,
  End       = 1u << 0,
  Semicolon = 1u << 1,
  RightParen= 1u << 2,
  Comma     = 1u << 3,
  Select    = 1u << 4,
  From      = 1u << 5,
  Where     = 1u << 6,
  Group     = 1u << 7,
  Having    = 1u << 8,
  Order     = 1u << 9,
  Limit     = 1u << 10,
  Union     = 1u << 11,
  Qualify   = 1u << 12,
  Window    = 1u << 13,
  Set       = 1u << 14,
  Values    = 1u << 15,
  Into      = 1u << 16,
  Returning = 1u << 17,
};

struct RecoverySet {
  std::uint32_t mask = 0;

  constexpr RecoverySet() noexcept = default;
  explicit constexpr RecoverySet(std::uint32_t m) noexcept : mask(m) {}
  constexpr RecoverySet(RecoveryAnchor a) noexcept : mask(static_cast<std::uint32_t>(a)) {}

  constexpr RecoverySet with(RecoveryAnchor a) const noexcept {
    return RecoverySet(mask | static_cast<std::uint32_t>(a));
  }
  constexpr RecoverySet merged(RecoverySet other) const noexcept {
    return RecoverySet(mask | other.mask);
  }
  constexpr bool has(RecoveryAnchor a) const noexcept {
    return (mask & static_cast<std::uint32_t>(a)) != 0u;
  }

  /**
   * Returns true if the given uppercase SQL keyword or punctuation symbol
   * belongs to this recovery FOLLOW set.
   */
  bool matches(std::string_view upperWordOrSym) const noexcept;

  static constexpr RecoverySet queryClauseBoundary() noexcept {
    return RecoverySet(
        static_cast<std::uint32_t>(RecoveryAnchor::End) |
        static_cast<std::uint32_t>(RecoveryAnchor::Semicolon) |
        static_cast<std::uint32_t>(RecoveryAnchor::RightParen) |
        static_cast<std::uint32_t>(RecoveryAnchor::From) |
        static_cast<std::uint32_t>(RecoveryAnchor::Where) |
        static_cast<std::uint32_t>(RecoveryAnchor::Group) |
        static_cast<std::uint32_t>(RecoveryAnchor::Having) |
        static_cast<std::uint32_t>(RecoveryAnchor::Order) |
        static_cast<std::uint32_t>(RecoveryAnchor::Limit) |
        static_cast<std::uint32_t>(RecoveryAnchor::Union) |
        static_cast<std::uint32_t>(RecoveryAnchor::Qualify) |
        static_cast<std::uint32_t>(RecoveryAnchor::Window) |
        static_cast<std::uint32_t>(RecoveryAnchor::Returning));
  }

  static constexpr RecoverySet statementBoundary() noexcept {
    return RecoverySet(
        static_cast<std::uint32_t>(RecoveryAnchor::End) |
        static_cast<std::uint32_t>(RecoveryAnchor::Semicolon));
  }
};

/**
 * Classifies an uppercase keyword or symbol into its RecoveryAnchor bit.
 */
RecoveryAnchor recoveryAnchorFor(std::string_view upperWordOrSym) noexcept;

} // namespace quesail::sql::compiler
