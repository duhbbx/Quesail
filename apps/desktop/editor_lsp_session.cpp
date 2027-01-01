// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor_lsp_session.hpp"
#include <exception>
#include <utility>

namespace quesail::desktop {

EditorLspSession::EditorLspSession(sql::lsp::LspServerOptions options)
    : server_(std::move(options)) {}

EditorLspSession::~EditorLspSession() {
  std::lock_guard<std::mutex> lock(mutex_);
  docVersions_.clear();
}

EditorLspSession &EditorLspSession::shared() {
  static EditorLspSession instance;
  return instance;
}

int EditorLspSession::nextVersionLocked(const std::string &uri) {
  auto it = docVersions_.find(uri);
  if (it == docVersions_.end()) {
    docVersions_.emplace(uri, 1);
    return 1;
  }
  it->second += 1;
  return it->second;
}

void EditorLspSession::syncDocument(const std::string &uri,
                                    sql::compiler::Dialect dialect,
                                    const std::string &text) {
  if (uri.empty()) return;
  std::lock_guard<std::mutex> lock(mutex_);
  const bool hadDoc = (docVersions_.find(uri) != docVersions_.end());
  const int prevVersion = hadDoc ? docVersions_[uri] : 0;
  const int version = nextVersionLocked(uri);
  try {
    server_.openOrUpdateDocument(uri, dialect, version, text);
  } catch (const std::exception &) {
    if (hadDoc) {
      docVersions_[uri] = prevVersion;
    } else {
      docVersions_.erase(uri);
    }
  }
}

void EditorLspSession::syncIncrementalEdit(const std::string &uri,
                                           std::size_t byteBegin,
                                           std::size_t byteEnd,
                                           std::string_view replacement) {
  if (uri.empty()) return;
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = docVersions_.find(uri);
  if (it == docVersions_.end()) return;
  const int nextVersion = it->second + 1;
  try {
    if (server_.applyIncrementalEdit(uri, byteBegin, byteEnd, replacement, nextVersion)) {
      it->second = nextVersion;
    }
  } catch (const std::exception &) {
    // Keep prior version and document state intact on failure.
  }
}

void EditorLspSession::closeDocument(const std::string &uri) {
  if (uri.empty()) return;
  std::lock_guard<std::mutex> lock(mutex_);
  docVersions_.erase(uri);
  try {
    server_.closeDocument(uri);
  } catch (const std::exception &) {
    // Document entry is already removed from version tracking.
  }
}

sql::compiler::CompletionResult EditorLspSession::completeAt(
    const std::string &uri,
    std::size_t byteOffset,
    const sql::compiler::CompletionOptions &opts) const {
  if (uri.empty()) return {};
  std::lock_guard<std::mutex> lock(mutex_);
  if (docVersions_.find(uri) == docVersions_.end()) return {};
  try {
    return server_.completeAt(uri, byteOffset, opts);
  } catch (const std::exception &) {
    return {};
  }
}

sql::lsp::LspHoverInfo EditorLspSession::hoverAt(const std::string &uri,
                                                 std::size_t byteOffset) const {
  if (uri.empty()) return {};
  std::lock_guard<std::mutex> lock(mutex_);
  if (docVersions_.find(uri) == docVersions_.end()) return {};
  try {
    return server_.hoverAt(uri, byteOffset);
  } catch (const std::exception &) {
    return {};
  }
}

std::optional<sql::lsp::LspLocation> EditorLspSession::definitionAt(
    const std::string &uri,
    std::size_t byteOffset) const {
  if (uri.empty()) return std::nullopt;
  std::lock_guard<std::mutex> lock(mutex_);
  if (docVersions_.find(uri) == docVersions_.end()) return std::nullopt;
  try {
    return server_.definitionAt(uri, byteOffset);
  } catch (const std::exception &) {
    return std::nullopt;
  }
}

sql::lsp::LspDiagnosticsBundle EditorLspSession::diagnosticsAndFixes(
    const std::string &uri,
    bool includeAdvisorAntiPatterns) const {
  if (uri.empty()) return {};
  std::lock_guard<std::mutex> lock(mutex_);
  if (docVersions_.find(uri) == docVersions_.end()) return {};
  try {
    return server_.diagnosticsAndFixes(uri, includeAdvisorAntiPatterns);
  } catch (const std::exception &) {
    return {};
  }
}

std::string EditorLspSession::formatDocument(
    const std::string &uri,
    std::optional<sql::compiler::SourceRange> range) const {
  if (uri.empty()) return {};
  std::lock_guard<std::mutex> lock(mutex_);
  if (docVersions_.find(uri) == docVersions_.end()) return {};
  try {
    return server_.formatDocument(uri, range);
  } catch (const std::exception &) {
    return {};
  }
}

std::string EditorLspSession::formatDirtyRanges(
    const std::string &uri,
    const std::vector<sql::compiler::SourceRange> &dirtyRanges) const {
  if (uri.empty()) return {};
  std::lock_guard<std::mutex> lock(mutex_);
  if (docVersions_.find(uri) == docVersions_.end()) return {};
  try {
    return server_.formatDirtyRanges(uri, dirtyRanges);
  } catch (const std::exception &) {
    return {};
  }
}

sql::compiler::AiValidationReport EditorLspSession::validateAiSql(
    const std::string &uri,
    std::string_view candidateSql) const {
  std::lock_guard<std::mutex> lock(mutex_);
  try {
    return server_.validateAiSql(uri, candidateSql);
  } catch (const std::exception &) {
    sql::compiler::AiValidationReport fallback;
    fallback.originalSql = std::string(candidateSql);
    fallback.repairedSql = std::string(candidateSql);
    return fallback;
  }
}

sql::optimizer::ExtendedEquivalenceReport EditorLspSession::checkEquivalenceWithWitness(
    const std::string &uri,
    std::string_view lhsSql,
    std::string_view rhsSql) const {
  std::lock_guard<std::mutex> lock(mutex_);
  try {
    return server_.checkEquivalenceWithWitness(uri, lhsSql, rhsSql);
  } catch (const std::exception &) {
    return {};
  }
}

sql::compiler::StyleInferenceReport EditorLspSession::inferFormatStyle(
    sql::compiler::Dialect dialect,
    const std::vector<std::string_view> &samples) const {
  std::lock_guard<std::mutex> lock(mutex_);
  try {
    return server_.inferFormatStyle(dialect, samples);
  } catch (const std::exception &) {
    return {};
  }
}

std::vector<sql::compiler::Diagnostic> EditorLspSession::lintWithPatternDsl(
    const std::string &uri,
    std::string_view dslText) const {
  if (uri.empty()) return {};
  std::lock_guard<std::mutex> lock(mutex_);
  if (docVersions_.find(uri) == docVersions_.end()) return {};
  try {
    return server_.lintWithPatternDsl(uri, dslText);
  } catch (const std::exception &) {
    return {};
  }
}

sql::optimizer::ConsolidatedIndexPlan EditorLspSession::solveWorkloadIndexes(
    const std::string &uri,
    const std::vector<sql::optimizer::WorkloadQuery> &workload,
    const sql::optimizer::WorkloadIndexSolverOptions &options) const {
  std::lock_guard<std::mutex> lock(mutex_);
  try {
    return server_.solveWorkloadIndexes(uri, workload, options);
  } catch (const std::exception &) {
    return {};
  }
}

sql::optimizer::SemanticOptReport EditorLspSession::optimizeSemantically(
    const std::string &uri,
    std::string_view sql,
    const sql::optimizer::SemanticOptConfig &config) const {
  std::lock_guard<std::mutex> lock(mutex_);
  try {
    return server_.optimizeSemantically(uri, sql, config);
  } catch (const std::exception &) {
    return {};
  }
}

sql::optimizer::MultiDialectExtractionReport EditorLspSession::extractMultiDialectSql(
    const std::string &uri,
    std::string_view sql,
    const std::vector<sql::compiler::DialectProfile> &targets) const {
  std::lock_guard<std::mutex> lock(mutex_);
  try {
    return server_.extractMultiDialectSql(uri, sql, targets);
  } catch (const std::exception &) {
    return {};
  }
}

sql::compiler::ProceduralDeepLoweringResult EditorLspSession::lowerProceduralMigration(
    sql::compiler::DialectProfile source,
    sql::compiler::DialectProfile target,
    std::string_view sql) const {
  std::lock_guard<std::mutex> lock(mutex_);
  try {
    return server_.lowerProceduralMigration(source, target, sql);
  } catch (const std::exception &) {
    return {};
  }
}

sql::optimizer::DifferentialTestSuite EditorLspSession::synthesizeDifferentialTests(
    const std::string &uri,
    sql::compiler::DialectProfile source,
    sql::compiler::DialectProfile target,
    std::string_view sourceSql,
    std::string_view targetSql) const {
  std::lock_guard<std::mutex> lock(mutex_);
  try {
    return server_.synthesizeDifferentialTests(uri, source, target, sourceSql, targetSql);
  } catch (const std::exception &) {
    return {};
  }
}

sql::optimizer::MigrationSafetyReport EditorLspSession::proveMigrationSafety(
    const std::string &uri,
    sql::compiler::DialectProfile profile,
    std::string_view upMigrationSql,
    const sql::optimizer::MigrationSafetyOptions &options) const {
  std::lock_guard<std::mutex> lock(mutex_);
  try {
    return server_.proveMigrationSafety(uri, profile, upMigrationSql, options);
  } catch (const std::exception &) {
    return {};
  }
}

bool EditorLspSession::hasDocument(const std::string &uri) const {
  if (uri.empty()) return false;
  std::lock_guard<std::mutex> lock(mutex_);
  return docVersions_.find(uri) != docVersions_.end();
}

bool EditorLspSession::loadSchemaSql(
    const std::string &uri,
    const std::string &sql,
    std::optional<sql::compiler::Dialect> dialect) {
  if (uri.empty()) return false;
  std::lock_guard<std::mutex> lock(mutex_);
  try {
    return server_.loadSchemaSql(uri, sql, dialect);
  } catch (const std::exception &) {
    return false;
  }
}

} // namespace quesail::desktop
