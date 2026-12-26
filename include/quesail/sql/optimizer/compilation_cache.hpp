// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/compilation.hpp"
#include "quesail/sql/compiler/quick_fix.hpp"
#include "quesail/sql/compiler/symbol_graph.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace quesail::sql::optimizer {

struct StatementCompilationCacheConfig {
  std::size_t maxEntries = 1024;
};

struct CachedStatementAnalysis {
  std::uint64_t statementHash = 0;
  std::string statementText;
  std::shared_ptr<const compiler::Compilation> compilation;
  std::vector<compiler::Diagnostic> compileDiagnostics;
  std::vector<compiler::Diagnostic> lintDiagnostics;
  std::vector<compiler::QuickFix> quickFixes;
  std::vector<compiler::SqlInlayHint> inlayHints;
  bool syntaxValid = false;
};

struct ScriptCacheAnalysis {
  std::vector<compiler::Diagnostic> diagnostics;
  std::vector<compiler::SqlInlayHint> inlayHints;
  std::size_t totalStatements = 0;
  std::size_t cacheHits = 0;
  std::size_t cacheMisses = 0;
  std::size_t cteCacheHits = 0;
  std::size_t cteCacheMisses = 0;
  std::size_t routineBlockHits = 0;
  std::size_t routineBlockMisses = 0;
  bool usedEarlyCutoff = false;
};

struct RoutineFlowCacheResult {
  std::vector<compiler::Diagnostic> diagnostics;
  std::size_t blockHits = 0;
  std::size_t blockMisses = 0;
  bool usedCache = false;
};

struct CompilationCacheStats {
  std::size_t entries = 0;
  std::uint64_t hits = 0;
  std::uint64_t misses = 0;
  std::uint64_t scriptEarlyCutoffs = 0;
  std::uint64_t scriptFallbacks = 0;
};

/**
 * Bounded statement-level semantic cache implementing lightweight salsa Early Cutoff:
 * unchanged Statement subtrees (identical contentHash + options + catalogVersion)
 * skip recompilation, lint, and inlay-hint recomputation while preserving exact
 * script-relative source offsets.
 */
class StatementCompilationCache {
public:
  explicit StatementCompilationCache(StatementCompilationCacheConfig config = {});
  StatementCompilationCache(const StatementCompilationCache &) = delete;
  StatementCompilationCache &operator=(const StatementCompilationCache &) = delete;

  std::shared_ptr<const CachedStatementAnalysis> analyzeStatement(
      std::uint64_t statementHash,
      std::string_view statementText,
      compiler::Dialect dialect,
      const compiler::LanguageOptions &langOptions,
      const compiler::CatalogSnapshot *catalog,
      std::uint64_t catalogVersion,
      const compiler::NameResolutionContext &names,
      const LintOptions &lintOptions,
      std::string_view file = "<cached>",
      std::uint64_t prefixStateHash = 0,
      bool computeInlayHints = true,
      bool computeQuickFixes = false,
      const cst::GreenNode *stmtGreen = nullptr);

  std::shared_ptr<const CachedStatementAnalysis> analyzeSingleStatement(
      std::string_view statementText,
      compiler::Dialect dialect,
      const compiler::LanguageOptions &langOptions,
      const compiler::CatalogSnapshot *catalog,
      std::uint64_t catalogVersion,
      const compiler::NameResolutionContext &names,
      const LintOptions &lintOptions,
      std::uint64_t prefixStateHash = 0,
      bool computeInlayHints = false,
      bool computeQuickFixes = false,
      std::string_view file = "<stmt>");

  ScriptCacheAnalysis analyzeScript(
      const std::shared_ptr<const cst::GreenNode> &cstRoot,
      std::string_view source,
      compiler::Dialect dialect,
      const compiler::LanguageOptions &langOptions,
      const compiler::CatalogSnapshot *catalog,
      std::uint64_t catalogVersion,
      const compiler::NameResolutionContext &names,
      const LintOptions &lintOptions,
      std::string_view file = "<script>");

  ScriptCacheAnalysis analyzeMultiCteStatement(
      const std::shared_ptr<const cst::GreenNode> &stmtNode,
      std::string_view statementText,
      compiler::Dialect dialect,
      const compiler::LanguageOptions &langOptions,
      const compiler::CatalogSnapshot *catalog,
      std::uint64_t catalogVersion,
      const compiler::NameResolutionContext &names,
      const LintOptions &lintOptions,
      std::uint64_t prefixStateHash = 0,
      std::string_view file = "<cte-script>");

  RoutineFlowCacheResult analyzeProceduralRoutineCached(
      compiler::Dialect dialect,
      std::string_view source,
      const compiler::LanguageOptions &langOptions = {},
      const compiler::CatalogSnapshot *catalog = nullptr,
      const compiler::NameResolutionContext &names = {},
      const LintOptions &lintOptions = {});

  CompilationCacheStats stats() const;
  void clear();

private:
  struct CacheKey {
    std::uint64_t contentHash = 0;
    std::uint64_t optionsHash = 0;
    std::uint64_t catalogVersion = 0;
    std::uint64_t prefixStateHash = 0;

    bool operator==(const CacheKey &other) const noexcept {
      return contentHash == other.contentHash &&
             optionsHash == other.optionsHash &&
             catalogVersion == other.catalogVersion &&
             prefixStateHash == other.prefixStateHash;
    }
  };

  struct CacheKeyHash {
    std::size_t operator()(const CacheKey &k) const noexcept {
      std::uint64_t h = k.contentHash;
      h ^= k.optionsHash + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
      h ^= k.catalogVersion + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
      h ^= k.prefixStateHash + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
      return static_cast<std::size_t>(h);
    }
  };

  struct CachedMemberFlow {
    std::string memberText;
    std::vector<compiler::Diagnostic> relativeDiagnostics; // Relative to member start byte 0
  };

  StatementCompilationCacheConfig config_;
  mutable std::mutex mutex_;
  std::unordered_map<CacheKey, std::shared_ptr<const CachedStatementAnalysis>, CacheKeyHash>
      entries_;
  std::deque<CacheKey> insertionOrder_;
  std::unordered_map<CacheKey, CachedMemberFlow, CacheKeyHash> routineMemberEntries_;
  std::deque<CacheKey> routineMemberOrder_;
  CompilationCacheStats stats_;
};

} // namespace quesail::sql::optimizer
