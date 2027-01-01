// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/lsp/server.hpp"
#include <cstddef>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace quesail::desktop {

// Thread-safe Desktop facade around quesail::sql::lsp::SqlLspServer.
// All methods may be invoked from background workers without blocking the GUI
// thread, and standard exceptions from the underlying server are caught so
// callers always receive bounded fallback results.
class EditorLspSession {
public:
  explicit EditorLspSession(sql::lsp::LspServerOptions options = {});
  ~EditorLspSession();

  EditorLspSession(const EditorLspSession &) = delete;
  EditorLspSession &operator=(const EditorLspSession &) = delete;
  EditorLspSession(EditorLspSession &&) = delete;
  EditorLspSession &operator=(EditorLspSession &&) = delete;

  // Process-wide shared LSP session backing open SQL workspace tabs.
  static EditorLspSession &shared();

  void syncDocument(const std::string &uri,
                    sql::compiler::Dialect dialect,
                    const std::string &text);

  void syncIncrementalEdit(const std::string &uri,
                           std::size_t byteBegin,
                           std::size_t byteEnd,
                           std::string_view replacement);

  void closeDocument(const std::string &uri);

  sql::compiler::CompletionResult completeAt(
      const std::string &uri,
      std::size_t byteOffset,
      const sql::compiler::CompletionOptions &opts = {}) const;

  sql::lsp::LspHoverInfo hoverAt(const std::string &uri,
                                 std::size_t byteOffset) const;

  std::optional<sql::lsp::LspLocation> definitionAt(
      const std::string &uri,
      std::size_t byteOffset) const;

  sql::lsp::LspDiagnosticsBundle diagnosticsAndFixes(
      const std::string &uri,
      bool includeAdvisorAntiPatterns = true) const;

  std::string formatDocument(
      const std::string &uri,
      std::optional<sql::compiler::SourceRange> range = std::nullopt) const;

  std::string formatDirtyRanges(
      const std::string &uri,
      const std::vector<sql::compiler::SourceRange> &dirtyRanges) const;

  sql::compiler::AiValidationReport validateAiSql(
      const std::string &uri,
      std::string_view candidateSql) const;

  sql::optimizer::ExtendedEquivalenceReport checkEquivalenceWithWitness(
      const std::string &uri,
      std::string_view lhsSql,
      std::string_view rhsSql) const;

  sql::compiler::StyleInferenceReport inferFormatStyle(
      sql::compiler::Dialect dialect,
      const std::vector<std::string_view> &samples) const;

  std::vector<sql::compiler::Diagnostic> lintWithPatternDsl(
      const std::string &uri,
      std::string_view dslText) const;

  sql::optimizer::ConsolidatedIndexPlan solveWorkloadIndexes(
      const std::string &uri,
      const std::vector<sql::optimizer::WorkloadQuery> &workload,
      const sql::optimizer::WorkloadIndexSolverOptions &options = {}) const;

  sql::optimizer::SemanticOptReport optimizeSemantically(
      const std::string &uri,
      std::string_view sql,
      const sql::optimizer::SemanticOptConfig &config = {}) const;

  sql::optimizer::MultiDialectExtractionReport extractMultiDialectSql(
      const std::string &uri,
      std::string_view sql,
      const std::vector<sql::compiler::DialectProfile> &targets) const;

  sql::compiler::ProceduralDeepLoweringResult lowerProceduralMigration(
      sql::compiler::DialectProfile source,
      sql::compiler::DialectProfile target,
      std::string_view sql) const;

  sql::optimizer::DifferentialTestSuite synthesizeDifferentialTests(
      const std::string &uri,
      sql::compiler::DialectProfile source,
      sql::compiler::DialectProfile target,
      std::string_view sourceSql,
      std::string_view targetSql) const;

  sql::optimizer::MigrationSafetyReport proveMigrationSafety(
      const std::string &uri,
      sql::compiler::DialectProfile profile,
      std::string_view upMigrationSql,
      const sql::optimizer::MigrationSafetyOptions &options = {}) const;

  bool hasDocument(const std::string &uri) const;

  bool loadSchemaSql(
      const std::string &uri,
      const std::string &sql,
      std::optional<sql::compiler::Dialect> dialect = std::nullopt);

private:
  int nextVersionLocked(const std::string &uri);

  mutable std::mutex mutex_;
  sql::lsp::SqlLspServer server_;
  std::unordered_map<std::string, int> docVersions_;
};

} // namespace quesail::desktop
