// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/cst/syntax_tree.hpp"
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace quesail::sql::cst {

using SymbolId = std::uint32_t;
inline constexpr SymbolId kInvalidSymbol = 0;

struct StringInternerConfig {
  std::size_t maxEntries = 65536;
  std::size_t maxBytes = 8 * 1024 * 1024;
  std::size_t maxStringBytes = 256;
};

struct StringInternerStats {
  std::size_t entries = 0;
  std::size_t totalBytes = 0;
  std::uint64_t hits = 0;
  std::uint64_t misses = 0;
  std::uint64_t bypassed = 0;
};

/**
 * Thread-safe bounded string interner assigning 32-bit SymbolId values.
 * Strings exceeding maxStringBytes or configured capacity bypass the table.
 */
class StringInterner {
public:
  explicit StringInterner(StringInternerConfig config = {});
  StringInterner(const StringInterner &) = delete;
  StringInterner &operator=(const StringInterner &) = delete;

  SymbolId intern(std::string_view text);
  std::optional<SymbolId> lookup(std::string_view text) const;
  std::string_view resolve(SymbolId id) const;
  StringInternerStats stats() const;
  void clear();

private:
  mutable std::mutex mutex_;
  StringInternerConfig config_;
  std::deque<std::string> storage_;
  std::unordered_map<std::string_view, SymbolId> index_;
  StringInternerStats stats_;
};

struct GreenNodeCacheConfig {
  std::size_t maxTokens = 32768;
  std::size_t maxNodes = 32768;
  std::size_t maxCachedNodeChildren = 16;
  std::size_t maxCachedTokenBytes = 256;
  StringInternerConfig interner;
};

struct GreenCacheStats {
  std::size_t cachedTokens = 0;
  std::size_t cachedNodes = 0;
  std::uint64_t tokenHits = 0;
  std::uint64_t tokenMisses = 0;
  std::uint64_t tokenBypassed = 0;
  std::uint64_t nodeHits = 0;
  std::uint64_t nodeMisses = 0;
  std::uint64_t nodeBypassed = 0;
  StringInternerStats interner;
};

/**
 * Bounded structural cache for deduplicating identical GreenToken and GreenNode
 * subtrees across statements and incremental edits.
 */
class GreenNodeCache {
public:
  explicit GreenNodeCache(GreenNodeCacheConfig config = {});
  GreenNodeCache(const GreenNodeCache &) = delete;
  GreenNodeCache &operator=(const GreenNodeCache &) = delete;

  StringInterner &interner() { return interner_; }
  const StringInterner &interner() const { return interner_; }

  std::shared_ptr<const GreenToken> internToken(
      SyntaxKind kind,
      compiler::TokenKind tokenKind,
      std::string_view text,
      std::string_view value,
      std::vector<GreenTrivia> leadingTrivia,
      std::vector<GreenTrivia> trailingTrivia,
      bool hasError = false);

  std::shared_ptr<const GreenNode> internNode(
      SyntaxKind kind,
      std::vector<GreenNode::Child> children,
      std::vector<compiler::Diagnostic> diagnostics = {},
      bool hasErrors = false,
      bool endsWithSemicolon = false,
      bool cleanBoundary = true);

  GreenCacheStats stats() const;
  void clear();

private:
  mutable std::mutex mutex_;
  GreenNodeCacheConfig config_;
  StringInterner interner_;
  std::unordered_map<std::uint64_t, std::vector<std::shared_ptr<const GreenToken>>> tokenBuckets_;
  std::unordered_map<std::uint64_t, std::vector<std::shared_ptr<const GreenNode>>> nodeBuckets_;
  GreenCacheStats stats_;
};

} // namespace quesail::sql::cst
