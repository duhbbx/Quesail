// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/cst/syntax_tree.hpp"
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace quesail::sql::cst {

using GreenArenaNodeId = std::uint32_t;
using GreenArenaTokenId = std::uint32_t;
using GreenArenaStringId = std::uint32_t;

inline constexpr std::uint32_t kInvalidArenaId = std::numeric_limits<std::uint32_t>::max();

/**
 * Lightweight C++17 non-owning contiguous view over arena slab storage.
 */
template <typename T>
struct ArenaSpan {
  const T *ptr = nullptr;
  std::size_t count = 0;

  constexpr const T *data() const noexcept { return ptr; }
  constexpr std::size_t size() const noexcept { return count; }
  constexpr bool empty() const noexcept { return count == 0; }
  constexpr const T *begin() const noexcept { return ptr; }
  constexpr const T *end() const noexcept { return ptr + count; }
  constexpr const T &operator[](std::size_t idx) const noexcept { return ptr[idx]; }
};

/**
 * Compact flat representation of a leading or trailing trivia leaf.
 */
struct FlatTrivia {
  GreenArenaStringId stringId = kInvalidArenaId;
  std::uint32_t byteLen = 0;
  std::uint8_t kind = 0;

  SyntaxKind syntaxKind() const noexcept { return static_cast<SyntaxKind>(kind); }
};
static_assert(sizeof(FlatTrivia) == 12, "FlatTrivia must remain 12 bytes");

/**
 * Compact flat representation of a GreenToken without per-token heap strings or vectors.
 */
struct FlatGreenToken {
  static constexpr std::uint8_t kFlagHasError = 1U << 0;

  GreenArenaStringId stringId = kInvalidArenaId;
  GreenArenaStringId valueStringId = kInvalidArenaId;
  std::uint32_t leadingTriviaBegin = 0;
  std::uint32_t leadingTriviaCount = 0;
  std::uint32_t trailingTriviaBegin = 0;
  std::uint32_t trailingTriviaCount = 0;
  std::uint32_t widthBytes = 0;
  std::uint8_t kind = 0;
  std::uint8_t tokenKind = 0;
  std::uint8_t flags = 0;
  std::uint8_t reserved = 0;

  SyntaxKind syntaxKind() const noexcept { return static_cast<SyntaxKind>(kind); }
  compiler::TokenKind compilerTokenKind() const noexcept {
    return static_cast<compiler::TokenKind>(tokenKind);
  }
  bool hasError() const noexcept { return (flags & kFlagHasError) != 0U; }
};
static_assert(sizeof(FlatGreenToken) == 32, "FlatGreenToken must remain 32 bytes");

/**
 * Single 4-byte tagged child reference:
 *   MSB 0 => GreenArenaTokenId
 *   MSB 1 => GreenArenaNodeId
 */
struct FlatChildRef {
  static constexpr std::uint32_t kNodeTag = 0x80000000U;
  static constexpr std::uint32_t kIndexMask = 0x7FFFFFFFU;

  std::uint32_t raw = kInvalidArenaId;

  static constexpr FlatChildRef forToken(GreenArenaTokenId id) noexcept {
    return FlatChildRef{id & kIndexMask};
  }
  static constexpr FlatChildRef forNode(GreenArenaNodeId id) noexcept {
    return FlatChildRef{(id & kIndexMask) | kNodeTag};
  }

  constexpr bool isValid() const noexcept { return raw != kInvalidArenaId; }
  constexpr bool isNode() const noexcept { return isValid() && (raw & kNodeTag) != 0U; }
  constexpr bool isToken() const noexcept { return isValid() && (raw & kNodeTag) == 0U; }
  constexpr std::uint32_t index() const noexcept { return raw & kIndexMask; }
};
static_assert(sizeof(FlatChildRef) == 4, "FlatChildRef must be exactly 4 bytes");

/**
 * Compact flat representation of a GreenNode stored contiguously inside GreenArena.
 */
struct FlatGreenNode {
  static constexpr std::uint8_t kFlagHasErrors = 1U << 0;
  static constexpr std::uint8_t kFlagEndsWithSemicolon = 1U << 1;
  static constexpr std::uint8_t kFlagCleanBoundary = 1U << 2;

  std::uint64_t contentHash = 0;
  std::uint32_t widthBytes = 0;
  std::uint32_t childBegin = 0;
  std::uint32_t childCount = 0;
  std::uint32_t diagBegin = 0;
  std::uint32_t diagCount = 0;
  std::uint8_t kind = 0;
  std::uint8_t flags = 0;
  std::uint16_t reserved = 0;

  SyntaxKind syntaxKind() const noexcept { return static_cast<SyntaxKind>(kind); }
  bool hasErrors() const noexcept { return (flags & kFlagHasErrors) != 0U; }
  bool endsWithSemicolon() const noexcept { return (flags & kFlagEndsWithSemicolon) != 0U; }
  bool cleanBoundary() const noexcept { return (flags & kFlagCleanBoundary) != 0U; }
};
static_assert(sizeof(FlatGreenNode) == 32, "FlatGreenNode must remain 32 bytes");

/**
 * Contiguous slab-allocated CST Green Arena with 32-bit handles and deduplicated string pool.
 * Eliminates per-node/per-token std::shared_ptr control blocks and heap std::string allocations.
 */
class GreenArena {
public:
  GreenArena() = default;

  void clear() noexcept;
  void reserve(std::size_t nodes,
               std::size_t tokens,
               std::size_t trivia = 0,
               std::size_t children = 0,
               std::size_t stringBytes = 0);

  GreenArenaNodeId packGreenTree(const GreenNode &root);
  std::shared_ptr<const GreenNode> unpackGreenTree(GreenArenaNodeId rootId) const;

  std::string arenaToText(GreenArenaNodeId rootId) const;
  void appendArenaText(GreenArenaNodeId rootId, std::string &out) const;
  std::size_t countFlatTokens(GreenArenaNodeId rootId) const noexcept;

  const FlatGreenNode &node(GreenArenaNodeId id) const { return nodes_.at(id); }
  const FlatGreenToken &token(GreenArenaTokenId id) const { return tokens_.at(id); }
  FlatChildRef child(std::size_t idx) const { return children_.at(idx); }

  std::string_view stringById(GreenArenaStringId id) const noexcept;
  std::string_view tokenText(const FlatGreenToken &tok) const noexcept {
    return stringById(tok.stringId);
  }
  std::string_view tokenValue(const FlatGreenToken &tok) const noexcept {
    return stringById(tok.valueStringId);
  }
  std::string_view triviaText(const FlatTrivia &t) const noexcept {
    return stringById(t.stringId);
  }

  ArenaSpan<FlatTrivia> leadingTrivia(const FlatGreenToken &tok) const noexcept;
  ArenaSpan<FlatTrivia> trailingTrivia(const FlatGreenToken &tok) const noexcept;
  ArenaSpan<FlatChildRef> childrenOf(const FlatGreenNode &n) const noexcept;
  ArenaSpan<compiler::Diagnostic> diagnosticsOf(const FlatGreenNode &n) const noexcept;

  std::size_t nodeCount() const noexcept { return nodes_.size(); }
  std::size_t tokenCount() const noexcept { return tokens_.size(); }
  std::size_t triviaCount() const noexcept { return trivia_.size(); }
  std::size_t childCount() const noexcept { return children_.size(); }
  std::size_t diagnosticCount() const noexcept { return diagnostics_.size(); }
  std::size_t stringCount() const noexcept { return stringSlices_.size(); }
  std::size_t stringBytes() const noexcept { return stringBuffer_.size(); }

  std::size_t arenaBytes() const noexcept;
  std::size_t arenaCapacityBytes() const noexcept;

  std::size_t dedupTokenHits() const noexcept { return dedupTokenHits_; }
  std::size_t dedupNodeHits() const noexcept { return dedupNodeHits_; }
  std::size_t dedupSavedBytes() const noexcept { return dedupSavedBytes_; }
  void setHashConsEnabled(bool enabled) noexcept { hashConsEnabled_ = enabled; }
  bool hashConsEnabled() const noexcept { return hashConsEnabled_; }

private:
  struct StringSlice {
    std::uint32_t offset = 0;
    std::uint32_t length = 0;
  };
  struct TokenSymbols {
    std::uint32_t textSymbol = 0;
    std::uint32_t valueSymbol = 0;
  };

  GreenArenaStringId internString(std::string_view text);
  void growStringTable();
  GreenArenaTokenId packToken(const GreenToken &tok);

  std::vector<FlatGreenNode> nodes_;
  std::vector<FlatGreenToken> tokens_;
  std::vector<FlatTrivia> trivia_;
  std::vector<FlatChildRef> children_;
  std::vector<compiler::Diagnostic> diagnostics_;
  std::vector<StringSlice> stringSlices_;
  std::string stringBuffer_;
  std::vector<GreenArenaStringId> stringTable_;
  std::unordered_map<GreenArenaTokenId, TokenSymbols> tokenSymbols_;
  std::unordered_map<std::uint64_t, std::vector<GreenArenaTokenId>> tokenHashCons_;
  std::unordered_map<std::uint64_t, std::vector<GreenArenaNodeId>> nodeHashCons_;
  std::size_t dedupTokenHits_ = 0;
  std::size_t dedupNodeHits_ = 0;
  std::size_t dedupSavedBytes_ = 0;
  bool hashConsEnabled_ = true;
};

/**
 * Estimates total heap memory retained by a shared_ptr-based GreenNode tree,
 * accounting for unique node/token structs, shared_ptr control blocks, vector buffers,
 * diagnostics, and non-SSO std::string heap allocations.
 */
std::size_t estimateSharedPtrTreeBytes(const GreenNode &root) noexcept;

struct CompactBlockStats {
  std::size_t packedBlocks = 0;
  std::size_t arenaBytes = 0;
  std::size_t estimatedHeapBytes = 0;
  std::size_t dedupNodeHits = 0;
  std::size_t dedupTokenHits = 0;
  std::size_t dedupSavedBytes = 0;

  double compressionRatio() const noexcept {
    return estimatedHeapBytes == 0
               ? 1.0
               : static_cast<double>(arenaBytes) / static_cast<double>(estimatedHeapBytes);
  }
};

/**
 * Thread-safe bounded store that compacts cold GreenNode CST subtrees into a
 * flat GreenArena keyed by content hash. Supports direct text reconstruction
 * without unpacking and on-demand reconstruction back into shared_ptr trees.
 */
class CompactGreenStore {
public:
  explicit CompactGreenStore(std::size_t maxBlocks = 4096) : maxBlocks_(maxBlocks) {}

  bool pack(std::uint64_t key, const GreenNode &root);
  bool contains(std::uint64_t key) const;
  std::string reconstructText(std::uint64_t key) const;
  std::shared_ptr<const GreenNode> unpack(std::uint64_t key) const;
  CompactBlockStats stats() const;
  void clear();

private:
  std::size_t maxBlocks_;
  mutable std::mutex mutex_;
  GreenArena arena_;
  std::unordered_map<std::uint64_t, GreenArenaNodeId> roots_;
  std::size_t estimatedHeapBytes_ = 0;
};

} // namespace quesail::sql::cst
