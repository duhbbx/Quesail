// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_kind.hpp"
#include "quesail/sql/compiler/types.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

using SymbolId = std::uint32_t;
inline constexpr SymbolId kInvalidSymbolId = std::numeric_limits<SymbolId>::max();

/**
 * Contiguous string arena + open-addressing hash table assigning compact
 * 32-bit SymbolIds for both exact text and ASCII-uppercase folded text.
 */
class SqlStringInterner {
public:
  SqlStringInterner();

  void clear() noexcept;
  void reserve(std::size_t symbols, std::size_t bytes);

  SymbolId intern(std::string_view text);
  SymbolId internFoldedUpper(std::string_view text);
  SymbolId find(std::string_view text) const noexcept;

  std::string_view resolve(SymbolId id) const noexcept;
  std::size_t symbolCount() const noexcept { return slices_.size(); }
  std::size_t arenaBytes() const noexcept { return arena_.size(); }
  std::size_t totalBytes() const noexcept;

private:
  struct Slice {
    std::uint32_t offset = 0;
    std::uint32_t length = 0;
    std::uint64_t hash = 0;
  };

  void growTable();

  std::string arena_;
  std::vector<Slice> slices_;
  std::vector<SymbolId> table_;
};

/**
 * Cache-friendly Struct-of-Arrays (SoA) token stream storing parallel compact
 * arrays instead of heap-allocated per-token std::string objects.
 */
struct SoaTokenStream {
  static constexpr std::uint16_t kFlagQuoted = 1U << 0;
  static constexpr std::uint16_t kFlagError = 1U << 1;

  std::vector<std::uint8_t> kinds;
  std::vector<std::uint32_t> offsets;
  std::vector<std::uint32_t> lengths;
  std::vector<SymbolId> symbolIds;
  std::vector<SymbolId> foldedSymbolIds;
  std::vector<std::uint16_t> flags;

  std::size_t size() const noexcept { return kinds.size(); }
  bool empty() const noexcept { return kinds.empty(); }
  TokenKind kindAt(std::size_t idx) const noexcept { return static_cast<TokenKind>(kinds[idx]); }
  std::string_view sliceAt(std::string_view sql, std::size_t idx) const noexcept {
    return sql.substr(offsets[idx], lengths[idx]);
  }
  std::size_t byteFootprint() const noexcept;
  void clear() noexcept;
  void reserve(std::size_t count);
};

SoaTokenStream tokenizeToSoa(std::string_view sql,
                             Dialect dialect,
                             SqlStringInterner &interner);

} // namespace quesail::sql::compiler
