// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/cst/syntax_tree.hpp"
#include <cstddef>
#include <cstdint>
#include <deque>
#include <list>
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
  std::size_t maxBytes = 16 * 1024 * 1024;
  std::size_t maxCachedNodeChildren = 16;
  std::size_t maxCachedTokenBytes = 256;
  StringInternerConfig interner;
};

struct GreenCacheStats {
  std::size_t cachedTokens = 0;
  std::size_t cachedNodes = 0;
  std::size_t cachedTokenBytes = 0;
  std::size_t cachedNodeBytes = 0;
  std::uint64_t tokenHits = 0;
  std::uint64_t tokenMisses = 0;
  std::uint64_t tokenBypassed = 0;
  std::uint64_t tokenEvictions = 0;
  std::uint64_t nodeHits = 0;
  std::uint64_t nodeMisses = 0;
  std::uint64_t nodeBypassed = 0;
  std::uint64_t nodeEvictions = 0;
  StringInternerStats interner;
};

/**
 * Bounded structural LRU cache for deduplicating identical GreenToken and
 * GreenNode subtrees across statements and incremental edits.
 */
class GreenNodeCache {
public:
  explicit GreenNodeCache(GreenNodeCacheConfig config = {});
  GreenNodeCache(const GreenNodeCache &) = delete;
  GreenNodeCache &operator=(const GreenNodeCache &) = delete;

  StringInterner &interner() { return interner_; }
  const StringInterner &interner() const { return interner_; }
  const GreenNodeCacheConfig &config() const noexcept { return config_; }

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
  struct TokenEntry {
    std::uint64_t hash = 0;
    std::size_t bytes = 0;
    std::shared_ptr<const GreenToken> token;
  };
  struct NodeEntry {
    std::uint64_t hash = 0;
    std::size_t bytes = 0;
    std::shared_ptr<const GreenNode> node;
  };
  using TokenList = std::list<TokenEntry>;
  using NodeList = std::list<NodeEntry>;

  void evictTokensLocked();
  void evictNodesLocked();

  mutable std::mutex mutex_;
  GreenNodeCacheConfig config_;
  StringInterner interner_;
  TokenList tokenLru_;
  NodeList nodeLru_;
  std::unordered_map<std::uint64_t, std::vector<TokenList::iterator>> tokenBuckets_;
  std::unordered_map<std::uint64_t, std::vector<NodeList::iterator>> nodeBuckets_;
  GreenCacheStats stats_;
};

/**
 * Exact byte edit range transforming an old SQL buffer into a new SQL buffer.
 */
struct CstEditRange {
  std::size_t oldBegin = 0;
  std::size_t oldEnd = 0;
  std::string replacement;
};

/**
 * Computes the minimal single contiguous edit range transforming oldText into
 * newText via UTF-8-safe longest common prefix and non-overlapping suffix.
 */
CstEditRange computeMinimalEditRange(std::string_view oldText, std::string_view newText);

/**
 * Reusable CST block classifications for sub-statement incremental reparsing.
 */
enum class CstBlockKind : std::uint8_t {
  CompoundBeginEnd,
  PackageMember,
  CteDefinition,
  Statement
};

struct CstBlockSpan {
  CstBlockKind kind = CstBlockKind::Statement;
  std::size_t beginByte = 0;
  std::size_t endByte = 0;
  std::size_t depth = 0;
  std::uint64_t contentHash = 0;
  bool cleanBoundary = true;
  std::shared_ptr<const GreenNode> node;
};

struct BlockGreenCacheConfig {
  std::size_t maxEntries = 1024;
  std::size_t maxBytes = 8 * 1024 * 1024;
};

struct BlockGreenCacheStats {
  std::size_t entries = 0;
  std::size_t approxBytes = 0;
  std::uint64_t hits = 0;
  std::uint64_t misses = 0;
  std::uint64_t evictions = 0;
  std::uint64_t invalidated = 0;
  std::size_t coldCompactedBlocks = 0;
  std::size_t coldArenaBytes = 0;
  std::uint64_t coldHits = 0;
};

class CompactGreenStore;

/**
 * Thread-safe bounded LRU cache of parsed reusable block GreenNodes keyed by
 * (contextDigest, blockKind, sourceHash) with exact source-text verification.
 */
class BlockGreenCache {
public:
  explicit BlockGreenCache(BlockGreenCacheConfig config = {});
  ~BlockGreenCache();
  BlockGreenCache(const BlockGreenCache &) = delete;
  BlockGreenCache &operator=(const BlockGreenCache &) = delete;

  std::shared_ptr<const GreenNode> lookup(std::uint64_t contextDigest,
                                          CstBlockKind kind,
                                          std::string_view sourceSlice);

  void insert(std::uint64_t contextDigest,
              CstBlockKind kind,
              std::string_view sourceSlice,
              std::shared_ptr<const GreenNode> node);

  std::size_t invalidateByText(std::string_view sourceSlice);
  void clear();
  BlockGreenCacheStats stats() const;
  const BlockGreenCacheConfig &config() const noexcept { return config_; }

private:
  struct Key {
    std::uint64_t contextDigest = 0;
    std::uint64_t sourceHash = 0;
    CstBlockKind kind = CstBlockKind::Statement;

    bool operator==(const Key &other) const noexcept {
      return contextDigest == other.contextDigest &&
             sourceHash == other.sourceHash &&
             kind == other.kind;
    }
  };
  struct KeyHash {
    std::size_t operator()(const Key &k) const noexcept;
  };
  struct Entry {
    Key key;
    std::string sourceText;
    std::shared_ptr<const GreenNode> node;
    std::size_t approxBytes = 0;
  };

  void evictLocked();

  mutable std::mutex mutex_;
  BlockGreenCacheConfig config_;
  std::list<Entry> lru_;
  std::unordered_map<Key, std::vector<std::list<Entry>::iterator>, KeyHash> buckets_;
  BlockGreenCacheStats stats_;
  std::unique_ptr<CompactGreenStore> coldStore_;
};

/**
 * Telemetry describing green-node and block-level reuse on the last parse/edit.
 */
struct BlockCstReuseStats {
  std::size_t totalGreenNodes = 0;
  std::size_t reusedGreenNodes = 0;
  std::size_t reparsedGreenNodes = 0;
  std::size_t totalBlocks = 0;
  std::size_t reusedBlocks = 0;
  std::size_t reparsedBlocks = 0;
  bool fellBackToFullReparse = false;
  std::string fallbackReason;

  double greenNodeReuseRatio() const noexcept {
    return totalGreenNodes == 0
               ? 0.0
               : static_cast<double>(reusedGreenNodes) /
                     static_cast<double>(totalGreenNodes);
  }
};

/**
 * Green-tree inspection and deep structural equivalence helpers.
 */
std::size_t countGreenNodes(const GreenNode &root);
std::size_t countSharedGreenNodes(const GreenNode &prevRoot, const GreenNode &nextRoot);
bool greenTokensEqual(const GreenToken &a, const GreenToken &b);
bool greenNodesEqual(const GreenNode &a, const GreenNode &b);

/**
 * Deterministic safety predicate deciding whether an edit must fall back to a
 * full reparse (quotes, comment markers, dollar-quote tags, Oracle alternative
 * quotes, delimiters, structural keywords, or nesting balance changes).
 */
bool detectBlockEditHazard(std::string_view oldText,
                           std::string_view newText,
                           const CstEditRange &edit,
                           std::string *reasonOut = nullptr);

/**
 * Identifies reusable sub-statement and statement blocks in a parsed Green CST
 * (BEGIN...END compound blocks, PACKAGE BODY member routines, WITH CTE
 * definitions, and clean Statement nodes).
 */
std::vector<CstBlockSpan> extractReusableCstBlocks(const GreenNode &root,
                                                   std::string_view source);

/**
 * Stateful block-level incremental CST reparsing engine.
 * Preserves exact structural and textual equivalence with parseSqlCst while
 * reusing unaffected Statement, PACKAGE BODY member, BEGIN...END, and CTE
 * green subtrees across edits.
 */
class IncrementalBlockCstEngine {
public:
  explicit IncrementalBlockCstEngine(
      compiler::Dialect dialect,
      std::string initialSql = {},
      compiler::LanguageOptions options = {},
      GreenNodeCacheConfig nodeCacheConfig = {},
      BlockGreenCacheConfig blockCacheConfig = {});

  void reset(std::string sql);
  BlockCstReuseStats applyEdit(const CstEditRange &edit);
  BlockCstReuseStats applyEdit(std::size_t oldBegin,
                               std::size_t oldEnd,
                               std::string replacement);
  BlockCstReuseStats update(std::string_view newSql);

  const std::string &text() const noexcept { return text_; }
  std::shared_ptr<const GreenNode> greenRoot() const noexcept { return green_; }
  std::shared_ptr<const RedNode> redRoot() const {
    return green_ ? RedNode::makeRoot(green_) : nullptr;
  }
  const std::vector<compiler::Diagnostic> &diagnostics() const noexcept {
    return diagnostics_;
  }
  const BlockCstReuseStats &lastStats() const noexcept { return stats_; }
  std::vector<CstBlockSpan> reusableBlocks() const;
  GreenCacheStats nodeCacheStats() const;
  BlockGreenCacheStats blockCacheStats() const;
  void clearCaches();

private:
  compiler::Dialect dialect_;
  compiler::LanguageOptions options_;
  std::uint64_t contextDigest_ = 0;
  std::shared_ptr<GreenNodeCache> nodeCache_;
  std::shared_ptr<BlockGreenCache> blockCache_;
  std::string text_;
  std::shared_ptr<const GreenNode> green_;
  std::vector<compiler::Diagnostic> diagnostics_;
  BlockCstReuseStats stats_;
};

namespace detail {

struct IncrementalSliceResult {
  std::vector<std::shared_ptr<const GreenNode>> statements;
  std::shared_ptr<const GreenToken> eofToken;
  std::vector<compiler::Diagnostic> unattributedDiagnostics;
  bool lexClean = true;
};

std::uint64_t computeBlockContextDigest(compiler::Dialect dialect,
                                        const compiler::LanguageOptions &options);

IncrementalSliceResult parseIncrementalSlice(
    compiler::Dialect dialect,
    std::string_view slice,
    const compiler::LanguageOptions &options,
    GreenNodeCache *nodeCache,
    BlockGreenCache *blockCache,
    std::uint64_t contextDigest);

std::shared_ptr<const GreenNode> assembleIncrementalScriptRoot(
    std::vector<std::shared_ptr<const GreenNode>> statements,
    std::shared_ptr<const GreenToken> eofToken,
    std::vector<compiler::Diagnostic> tailDiagsRelativeToEof,
    std::vector<compiler::Diagnostic> &outAbsoluteDiagnostics);

bool tryBlockLevelIncrementalUpdate(
    compiler::Dialect dialect,
    const compiler::LanguageOptions &options,
    std::uint64_t contextDigest,
    const std::string &oldText,
    const std::string &newText,
    const CstEditRange &edit,
    const std::shared_ptr<const GreenNode> &oldRoot,
    GreenNodeCache *nodeCache,
    BlockGreenCache *blockCache,
    std::shared_ptr<const GreenNode> &outRoot,
    std::vector<compiler::Diagnostic> &outDiagnostics,
    BlockCstReuseStats &outStats);

struct SubBlockSpliceResult {
  bool matched = false;
  std::shared_ptr<const GreenNode> newNode;
  std::size_t reusedBlocks = 0;
  std::size_t reparsedBlocks = 0;
};

SubBlockSpliceResult trySpliceSubBlock(
    const std::shared_ptr<const GreenNode> &node,
    std::size_t nodeAbsBegin,
    std::size_t editBegin,
    std::size_t editEnd,
    std::ptrdiff_t delta,
    bool insidePackageBody,
    compiler::Dialect dialect,
    std::string_view newText,
    const compiler::LanguageOptions &options,
    std::uint64_t contextDigest,
    GreenNodeCache *nodeCache,
    BlockGreenCache *blockCache);

bool isValidUtf8Strict(std::string_view input);

} // namespace detail

} // namespace quesail::sql::cst
