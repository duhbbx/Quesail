// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/compilation.hpp"
#include "quesail/sql/compiler/incremental.hpp"
#include "quesail/sql/compiler/outline.hpp"
#include "quesail/sql/compiler/quick_fix.hpp"
#include "quesail/sql/cst/green_cache.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/optimizer/compilation_cache.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include "quesail/sql/optimizer/query_graph_catalog.hpp"
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace quesail::sql::optimizer {

/**
 * Cooperative cancellation token bound to a document revision epoch.
 * Cheap to copy, lock-free to poll inside parser/sema/lint pipelines.
 */
class CancelToken {
public:
  CancelToken() = default;
  CancelToken(std::shared_ptr<const std::atomic<bool>> flag,
              std::uint64_t epoch) noexcept
      : flag_(std::move(flag)), epoch_(epoch) {}

  bool isCancelled() const noexcept {
    return flag_ != nullptr && flag_->load(std::memory_order_acquire);
  }
  explicit operator bool() const noexcept { return flag_ != nullptr; }
  std::uint64_t epoch() const noexcept { return epoch_; }
  static CancelToken none() noexcept { return {}; }

private:
  std::shared_ptr<const std::atomic<bool>> flag_;
  std::uint64_t epoch_ = 0;
};

/**
 * Owning cancellation handle that preempts all issued CancelToken copies.
 */
class CancelSource {
public:
  explicit CancelSource(std::uint64_t epoch = 1)
      : flag_(std::make_shared<std::atomic<bool>>(false)), epoch_(epoch) {}

  CancelToken token() const { return CancelToken(flag_, epoch_); }
  void cancel() noexcept {
    if (flag_) flag_->store(true, std::memory_order_release);
  }
  bool isCancelled() const noexcept {
    return flag_ != nullptr && flag_->load(std::memory_order_acquire);
  }
  std::uint64_t epoch() const noexcept { return epoch_; }

private:
  std::shared_ptr<std::atomic<bool>> flag_;
  std::uint64_t epoch_ = 0;
};

struct QueryGraphStats {
  std::uint64_t revision = 0;
  std::uint64_t cstRecomputes = 0;
  std::uint64_t cstEarlyCutoffs = 0;
  std::uint64_t compileRecomputes = 0;
  std::uint64_t lintRecomputes = 0;
  std::uint64_t lintEarlyCutoffs = 0;
  std::uint64_t signatureEarlyCutoffs = 0;
  std::uint64_t incrementalBlockEdits = 0;
  std::uint64_t incrementalBlockReusedNodes = 0;
  std::uint64_t incrementalBlockTotalNodes = 0;
  std::uint64_t incrementalBlockReusedBlocks = 0;
  std::uint64_t cancelledTasks = 0;
  std::uint64_t durabilityFastSkips = 0;
  std::uint64_t coldCompactedBlocks = 0;
  std::uint64_t coldBlockHits = 0;
  std::uint64_t coldArenaBytes = 0;
  std::uint64_t singlePassCstParses = 0;
  std::uint64_t cstLintRecomputes = 0;
  std::uint64_t cstLintEarlyCutoffs = 0;
  std::uint64_t catalogEarlyCutoffs = 0;
  std::uint64_t tableGranularCatalogSkips = 0;
  std::uint64_t crossDocEarlyCutoffs = 0;
  std::uint64_t catalogTrackedTables = 0;
};

struct CachedScriptContextAnalysis {
  std::vector<compiler::Diagnostic> diagnostics;
  std::vector<compiler::QuickFix> quickFixes;
  std::shared_ptr<const compiler::Compilation> compilation;
  std::vector<std::pair<std::size_t, std::shared_ptr<const compiler::ModelProgram>>> observedModels;
  bool metadataUsed = false;
  bool usedEarlyCutoff = false;
};

/**
 * Demand-driven incremental query graph (lightweight Salsa pattern) over
 * SQL text -> Green CST -> Compilation -> Lint Diagnostics & Inlay Hints.
 * Normalizes whitespace and comments into a semantic token fingerprint so
 * trivial formatting edits stop recomputation at CST parsing (Early Cutoff).
 */
class SqlQueryGraph {
public:
  explicit SqlQueryGraph(StatementCompilationCacheConfig cacheConfig = {});
  SqlQueryGraph(const SqlQueryGraph &) = delete;
  SqlQueryGraph &operator=(const SqlQueryGraph &) = delete;

  void setDocumentText(std::string uri, std::string text);
  cst::BlockCstReuseStats applyIncrementalEdit(
      const std::string &uri,
      std::size_t oldBegin,
      std::size_t oldEnd,
      std::string_view replacement);
  void setDocumentDialect(std::string uri, compiler::Dialect dialect,
                          compiler::LanguageOptions lang = {});
  void setCatalogSnapshot(std::uint64_t catalogVersion,
                          const compiler::CatalogSnapshot *catalog,
                          compiler::NameResolutionContext names);
  void registerDocumentProducers(const std::string &uri,
                                 std::vector<std::string> objectNames);
  void invalidateCatalogObjects(const std::vector<std::string> &objectNames);
  void setLintOptions(LintOptions opts);
  std::uint64_t bumpWorkspaceRevision();
  void setWorkspaceRevision(std::uint64_t rev);
  std::uint64_t workspaceRevision() const;
  std::uint64_t bumpDurability(compiler::InputDurability durability);
  std::uint64_t durabilityRevision(compiler::InputDurability durability) const;
  void setBlockCacheConfig(cst::BlockGreenCacheConfig config);
  void removeDocument(std::string_view uri);

  CancelToken beginEpoch(const std::string &uri);
  void cancelActiveEpoch(const std::string &uri);
  bool isEpochCancelled(const CancelToken &token) const noexcept;

  std::shared_ptr<const cst::GreenNode> parseCst(const std::string &uri);
  std::shared_ptr<const cst::GreenNode> cachedCst(
      const std::string &uri,
      std::string_view expectedText,
      compiler::Dialect dialect,
      const compiler::LanguageOptions &lang) const;
  std::shared_ptr<const compiler::Compilation> cachedCompilation(
      const std::string &uri) const;
  void storeCompilation(
      const std::string &uri,
      std::shared_ptr<const compiler::Compilation> compilation);
  std::optional<compiler::SqlOutline> cachedOutline(
      const std::string &uri) const;
  compiler::SqlOutline outline(const std::string &uri);
  void storeOutline(
      const std::string &uri,
      compiler::SqlOutline outline,
      std::string_view text,
      compiler::Dialect dialect,
      const compiler::LanguageOptions &lang);
  std::uint64_t semanticTokenDigest(const std::string &uri) const;
  std::uint64_t signatureDigest(const std::string &uri) const;
  void storeExternalCst(
      const std::string &uri,
      const std::shared_ptr<const cst::GreenNode> &greenRoot,
      std::string_view text,
      compiler::Dialect dialect,
      const compiler::LanguageOptions &lang);
  std::vector<compiler::Diagnostic> diagnostics(const std::string &uri);
  std::vector<compiler::Diagnostic> cstDiagnostics(const std::string &uri);
  std::vector<compiler::Diagnostic> cstDiagnostics(const std::string &uri, const LintOptions &opts);
  std::vector<compiler::SqlInlayHint> inlayHints(const std::string &uri);

  ScriptCacheAnalysis analyzeWithExternalCst(
      const std::string &uri,
      const std::shared_ptr<const cst::GreenNode> &greenRoot,
      std::string_view text,
      compiler::Dialect dialect,
      const compiler::LanguageOptions &lang,
      const compiler::CatalogSnapshot *catalog,
      std::uint64_t catalogVersion,
      const compiler::NameResolutionContext &names,
      const LintOptions &lintOpts);

  std::shared_ptr<const CachedStatementAnalysis> analyzeSingleStatement(
      std::string_view statementText,
      compiler::Dialect dialect,
      const compiler::LanguageOptions &lang,
      const compiler::CatalogSnapshot *catalog,
      std::uint64_t catalogVersion,
      const compiler::NameResolutionContext &names,
      const LintOptions &lintOpts,
      std::uint64_t prefixStateHash = 0,
      bool computeInlayHints = false,
      bool computeQuickFixes = false,
      std::string_view file = "<stmt>");

  CachedScriptContextAnalysis analyzeScriptContext(
      const std::string &uri,
      std::string_view text,
      compiler::Dialect dialect,
      const compiler::LanguageOptions &lang,
      const compiler::CatalogSnapshot *catalog,
      std::uint64_t catalogVersion,
      const compiler::NameResolutionContext &names,
      const LintOptions &lintOpts,
      bool procedural,
      bool runScriptContext,
      bool computeQuickFixes = true,
      CancelToken cancel = {});

  const StatementCompilationCache &cache() const { return cache_; }
  QueryGraphStats stats() const;

private:
  struct DocumentState {
    std::string uri;
    std::string text;
    compiler::Dialect dialect = compiler::Dialect::PostgreSQL;
    compiler::LanguageOptions langOptions;
    std::uint64_t inputRev = 0;
    std::uint64_t dialectRev = 0;
    std::uint64_t cstVerifiedAt = 0;
    std::uint64_t cstChangedAt = 0;
    std::uint64_t lastSemanticFingerprint = 0;
    bool hasSemanticFp = false;
    std::uint64_t signatureDigest = 0;
    bool hasSignatureDigest = false;
    std::uint64_t lastExternalOptionsHash = 0;
    std::shared_ptr<const cst::GreenNode> cstRoot;
    std::unique_ptr<cst::IncrementalBlockCstEngine> blockEngine;
    compiler::Dialect blockEngineDialect = compiler::Dialect::PostgreSQL;
    compiler::SqlExtension blockEngineExtension = compiler::SqlExtension::None;

    std::uint64_t activeEpoch = 0;
    std::shared_ptr<CancelSource> activeCancel;

    std::uint64_t diagVerifiedAt = 0;
    std::uint64_t inlayVerifiedAt = 0;
    ScriptCacheAnalysis cachedAnalysis;
    std::uint64_t cstLintVerifiedAt = 0;
    std::uint64_t cstLintOptsHash = 0;
    std::vector<compiler::Diagnostic> cachedCstLintDiags;

    std::shared_ptr<const compiler::Compilation> cachedCompilationPtr;
    std::uint64_t compilationVerifiedAt = 0;

    std::optional<compiler::SqlOutline> cachedOutlineData;
    std::uint64_t outlineVerifiedAt = 0;
    compiler::Dialect outlineDialect = compiler::Dialect::PostgreSQL;
    compiler::SqlExtension outlineExtension = compiler::SqlExtension::None;

    std::uint64_t scriptCtxFingerprint = 0;
    std::uint64_t scriptCtxOptionsHash = 0;
    std::uint64_t scriptCtxVerifiedAt = 0;
    std::uint64_t scriptCtxMediumRev = 0;
    std::uint64_t scriptCtxHighRev = 0;
    CachedScriptContextAnalysis cachedScriptContext;

    compiler::StatementDependencySet catalogDeps;
    bool hasCatalogDeps = false;
    std::vector<std::string> producedObjects;
    std::uint64_t producerChangedAt = 0;
    std::uint64_t lastProducerSig = 0;
    bool hasProducerSig = false;
  };

  mutable std::mutex mutex_;
  std::uint64_t revision_ = 0;
  std::array<std::uint64_t, 3> durabilityRevs_{{1, 1, 1}};
  cst::BlockGreenCacheConfig blockCacheConfig_{};
  std::uint64_t catalogVersion_ = 0;
  std::uint64_t catalogChangedAt_ = 0;
  std::uint64_t lintOptsChangedAt_ = 0;
  std::uint64_t workspaceRevision_ = 0;
  std::uint64_t workspaceChangedAt_ = 0;
  const compiler::CatalogSnapshot *catalog_ = nullptr;
  compiler::NameResolutionContext names_{};
  LintOptions lintOptions_{};
  StatementCompilationCache cache_;
  std::unordered_map<std::string, DocumentState> docs_;
  CatalogTableTracker catalogTracker_;
  std::unordered_map<std::string, std::string> objectProducers_;
  std::unordered_map<std::string, std::uint64_t> producerSigChangedAt_;
  QueryGraphStats stats_{};

  void ensureCstLocked(DocumentState &doc);
  void ensureAnalysisLocked(DocumentState &doc);
  std::uint64_t effectiveProducerChangeRevLocked(
      const compiler::StatementDependencySet &deps) const;
  void syncProducerSignatureLocked(DocumentState &doc,
                                   std::uint64_t newSig,
                                   bool countCutoff);
};

} // namespace quesail::sql::optimizer
