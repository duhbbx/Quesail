// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/catalog.hpp"
#include "quesail/sql/compiler/compilation.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/compiler/formatter_v16.hpp"
#include "quesail/sql/compiler/ide_v16_intellisense.hpp"
#include "quesail/sql/compiler/procedural_deep_lowering.hpp"
#include "quesail/sql/compiler/symbol_graph.hpp"
#include "quesail/sql/compiler/workspace_index.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/optimizer/compilation_cache.hpp"
#include "quesail/sql/optimizer/counterexample_generator.hpp"
#include "quesail/sql/optimizer/dialect_cost_extractor.hpp"
#include "quesail/sql/optimizer/differential_test_synth.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include "quesail/sql/optimizer/migration_safety_prover.hpp"
#include "quesail/sql/optimizer/query_graph.hpp"
#include "quesail/sql/optimizer/semantic_query_opt.hpp"
#include "quesail/sql/optimizer/workload_index_advisor.hpp"
#include <istream>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace quesail::sql::lsp {

struct LspServerOptions {
  compiler::Dialect defaultDialect = compiler::Dialect::PostgreSQL;
  compiler::LanguageOptions language;
  compiler::NameResolutionContext names;
  compiler::FormatStyle formatStyle;
  optimizer::LintOptions lintOptions;
  compiler::MemoryCatalog catalog;
};

struct LspResponse {
  // Outgoing JSON-RPC messages (replies or server notifications such as
  // textDocument/publishDiagnostics), unframed JSON strings.
  std::vector<std::string> outgoingJsonMessages;
  bool shouldExit = false;
  int exitCode = 0;
};

struct LspHoverInfo {
  bool found = false;
  compiler::SourceRange range{};
  std::string markdown;
  std::string symbolName;
  std::string inferredType;
};

struct LspLocation {
  std::string uri;
  compiler::SourceRange range{};
  std::string symbolName;
  bool fromWorkspaceIndex = false;
};

struct LspDiagnosticsBundle {
  std::vector<compiler::Diagnostic> diagnostics;
  std::vector<compiler::QuickFix> quickFixes;
  std::vector<compiler::SqlInlayHint> inlayHints;
};

class SqlLspServer {
public:
  explicit SqlLspServer(LspServerOptions options = {});

  LspServerOptions &options() { return options_; }
  const LspServerOptions &options() const { return options_; }

  compiler::SqlWorkspaceStubIndex &workspaceIndex() { return workspaceIndex_; }
  const compiler::SqlWorkspaceStubIndex &workspaceIndex() const {
    return workspaceIndex_;
  }

  void setWorkspaceRoot(std::string rootDir, std::string cacheFilePath = {});
  std::optional<compiler::WorkspaceScanStats> lastWorkspaceScanStats() const {
    return lastWorkspaceScanStats_;
  }

  // Register or refresh an external DDL/schema SQL document for LSP resolution.
  bool loadSchemaSql(std::string_view uri,
                     std::string_view sql,
                     std::optional<compiler::Dialect> dialect = std::nullopt);

  std::optional<cst::IncrementalCstStats> lastCstStats(
      std::string_view uri) const;
  std::optional<optimizer::ScriptCacheAnalysis> lastAnalysisStats(
      std::string_view uri) const;
  const optimizer::StatementCompilationCache &compilationCache() const {
    return queryGraph_.cache();
  }
  optimizer::QueryGraphStats queryGraphStats() const {
    return queryGraph_.stats();
  }

  // Handle a single unframed JSON-RPC 2.0 request/notification payload.
  LspResponse handleMessage(std::string_view jsonRpcMessage);

  // Direct in-process editor pipeline (zero JSON-RPC framing overhead).
  // Callers sharing a SqlLspServer across threads must synchronize externally.
  void openOrUpdateDocument(std::string uri,
                            compiler::Dialect dialect,
                            int version,
                            std::string text);
  bool applyIncrementalEdit(std::string_view uri,
                            std::size_t byteBegin,
                            std::size_t byteEnd,
                            std::string_view replacement,
                            int version);
  void closeDocument(std::string_view uri);

  compiler::CompletionResult completeAt(std::string_view uri,
                                         std::size_t byteOffset,
                                         const compiler::CompletionOptions &opts = {}) const;
  LspHoverInfo hoverAt(std::string_view uri, std::size_t byteOffset) const;
  std::optional<LspLocation> definitionAt(std::string_view uri, std::size_t byteOffset) const;
  LspDiagnosticsBundle diagnosticsAndFixes(std::string_view uri,
                                           bool includeAdvisorAntiPatterns = true) const;
  std::string formatDocument(std::string_view uri,
                             std::optional<compiler::SourceRange> range = std::nullopt) const;

  std::string formatDirtyRanges(
      std::string_view uri,
      const std::vector<compiler::SourceRange> &dirtyRanges) const;
  compiler::AiValidationReport validateAiSql(
      std::string_view uri,
      std::string_view candidateSql) const;
  optimizer::ExtendedEquivalenceReport checkEquivalenceWithWitness(
      std::string_view uri,
      std::string_view lhsSql,
      std::string_view rhsSql) const;
  compiler::StyleInferenceReport inferFormatStyle(
      compiler::Dialect dialect,
      const std::vector<std::string_view> &samples) const;
  std::vector<compiler::Diagnostic> lintWithPatternDsl(
      std::string_view uri,
      std::string_view dslText) const;

  optimizer::ConsolidatedIndexPlan solveWorkloadIndexes(
      std::string_view uri,
      const std::vector<optimizer::WorkloadQuery> &workload,
      const optimizer::WorkloadIndexSolverOptions &options = {}) const;
  optimizer::SemanticOptReport optimizeSemantically(
      std::string_view uri,
      std::string_view sql,
      const optimizer::SemanticOptConfig &config = {}) const;
  optimizer::MultiDialectExtractionReport extractMultiDialectSql(
      std::string_view uri,
      std::string_view sql,
      const std::vector<compiler::DialectProfile> &targets) const;
  compiler::ProceduralDeepLoweringResult lowerProceduralMigration(
      compiler::DialectProfile source,
      compiler::DialectProfile target,
      std::string_view sql) const;
  optimizer::DifferentialTestSuite synthesizeDifferentialTests(
      std::string_view uri,
      compiler::DialectProfile source,
      compiler::DialectProfile target,
      std::string_view sourceSql,
      std::string_view targetSql) const;
  optimizer::MigrationSafetyReport proveMigrationSafety(
      std::string_view uri,
      compiler::DialectProfile profile,
      std::string_view upMigrationSql,
      const optimizer::MigrationSafetyOptions &options = {}) const;

  // Blocking stdio transport loop using standard `Content-Length` framing.
  int runStdioLoop(std::istream &in, std::ostream &out);

  // Helpers exposed for unit testing and CLI reuse.
  static bool readFramedMessage(std::istream &in, std::string &payloadOut);
  static void writeFramedMessage(std::ostream &out, std::string_view payload);

private:
  struct OpenDocument {
    std::string uri;
    compiler::Dialect dialect = compiler::Dialect::PostgreSQL;
    int version = 0;
    std::string text;
    mutable std::shared_ptr<compiler::Compilation> compilation;
    std::unique_ptr<cst::IncrementalCstSession> cstSession;
    cst::IncrementalCstStats lastCstStats{};
    std::vector<compiler::Diagnostic> diagnostics;
    std::vector<compiler::SqlInlayHint> inlayHints;
    optimizer::ScriptCacheAnalysis lastAnalysisStats{};
  };

  struct ExternalSchemaDoc {
    compiler::Dialect dialect = compiler::Dialect::PostgreSQL;
    std::string sql;
  };

  void rebuildEffectiveCatalog();
  const std::shared_ptr<compiler::Compilation> &ensureCompilation(const OpenDocument &doc) const;
  void reanalyzeDocument(OpenDocument &doc, bool cstAlreadyUpdated = false);
  std::string buildPublishDiagnosticsNotification(const OpenDocument &doc) const;

  LspServerOptions options_;
  compiler::MemoryCatalog effectiveCatalog_;
  std::uint64_t catalogVersion_ = 1;
  optimizer::SqlQueryGraph queryGraph_;
  compiler::SqlWorkspaceStubIndex workspaceIndex_;
  std::string workspaceRoot_;
  std::string workspaceCachePath_;
  std::optional<compiler::WorkspaceScanStats> lastWorkspaceScanStats_;
  std::unordered_map<std::string, ExternalSchemaDoc> externalSchemas_;
  std::unordered_map<std::string, OpenDocument> documents_;
  bool shutdownRequested_ = false;
};

// Format SQL compiler and lint diagnostics as a SARIF 2.1.0 JSON document.
std::string formatLintDiagnosticsAsSarif(
    std::string_view artifactUri,
    std::string_view source,
    const std::vector<compiler::Diagnostic> &diagnostics,
    std::string_view toolVersion = "0.62.0");

// Format SQL compiler and lint diagnostics as structured JSON.
std::string formatLintDiagnosticsAsJson(
    std::string_view artifactUri,
    std::string_view source,
    const std::vector<compiler::Diagnostic> &diagnostics);

} // namespace quesail::sql::lsp
