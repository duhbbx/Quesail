#pragma once

#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/optimizer/compilation_cache.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace quesail::sql::optimizer {

struct QueryGraphStats {
  std::uint64_t revision = 0;
  std::uint64_t cstRecomputes = 0;
  std::uint64_t cstEarlyCutoffs = 0;
  std::uint64_t compileRecomputes = 0;
  std::uint64_t lintRecomputes = 0;
  std::uint64_t lintEarlyCutoffs = 0;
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
  void setDocumentDialect(std::string uri, compiler::Dialect dialect,
                          compiler::LanguageOptions lang = {});
  void setCatalogSnapshot(std::uint64_t catalogVersion,
                          const compiler::CatalogSnapshot *catalog,
                          compiler::NameResolutionContext names);
  void setLintOptions(LintOptions opts);
  void removeDocument(std::string_view uri);

  std::shared_ptr<const cst::GreenNode> parseCst(const std::string &uri);
  std::vector<compiler::Diagnostic> diagnostics(const std::string &uri);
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
    std::uint64_t lastExternalOptionsHash = 0;
    std::shared_ptr<const cst::GreenNode> cstRoot;

    std::uint64_t diagVerifiedAt = 0;
    std::uint64_t inlayVerifiedAt = 0;
    ScriptCacheAnalysis cachedAnalysis;
  };

  mutable std::mutex mutex_;
  std::uint64_t revision_ = 0;
  std::uint64_t catalogVersion_ = 0;
  std::uint64_t catalogChangedAt_ = 0;
  std::uint64_t lintOptsChangedAt_ = 0;
  const compiler::CatalogSnapshot *catalog_ = nullptr;
  compiler::NameResolutionContext names_{};
  LintOptions lintOptions_{};
  StatementCompilationCache cache_;
  std::unordered_map<std::string, DocumentState> docs_;
  QueryGraphStats stats_{};

  void ensureCstLocked(DocumentState &doc);
  void ensureAnalysisLocked(DocumentState &doc);
};

} // namespace quesail::sql::optimizer
