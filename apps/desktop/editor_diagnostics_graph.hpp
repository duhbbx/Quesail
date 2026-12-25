#pragma once

#include "quesail/metadata_cache.hpp"
#include "quesail/sql/optimizer/query_graph.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace quesail::desktop {

std::string editorDocumentUri(const void *editorPtr);

std::uint64_t computeEditorCatalogTag(
    const quesail::MetadataSnapshotPtr &snapshot,
    const QVector<quesail::MetadataSnapshotPtr> &related);

std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> createEditorQueryGraph(
    std::size_t maxEntries = 256);

std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> ensureEditorQueryGraph(
    std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> graph);

quesail::sql::optimizer::CancelToken beginEditorGraphEpoch(
    const std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> &graph,
    const std::string &uri);

void cancelEditorGraphEpoch(
    const std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> &graph,
    const std::string &uri);

quesail::sql::cst::BlockCstReuseStats syncEditorGraphEdit(
    const std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> &graph,
    const std::string &uri,
    quesail::sql::compiler::Dialect dialect,
    const quesail::sql::compiler::LanguageOptions &options,
    std::string_view previousText,
    std::size_t byteBegin,
    std::size_t byteEnd,
    std::string_view replacement);

void warmEditorGraphCst(
    const std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> &graph,
    const std::string &uri,
    quesail::sql::compiler::Dialect dialect,
    const quesail::sql::compiler::LanguageOptions &options,
    const std::shared_ptr<const quesail::sql::cst::GreenNode> &greenRoot,
    std::string_view text);

quesail::sql::optimizer::CachedScriptContextAnalysis analyzeEditorScriptWithGraph(
    const std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> &graph,
    const std::string &uri,
    std::string_view source,
    quesail::sql::compiler::Dialect dialect,
    const quesail::sql::compiler::LanguageOptions &options,
    const quesail::sql::compiler::CatalogSnapshot *catalog,
    std::uint64_t catalogVersion,
    const quesail::sql::compiler::NameResolutionContext &names,
    const quesail::sql::optimizer::LintOptions &lintOpts,
    bool procedural,
    bool runScriptContext,
    bool computeQuickFixes,
    quesail::sql::optimizer::CancelToken cancel = {});

quesail::sql::optimizer::LintOptions buildEditorLintOptions(
    bool staticLint,
    const QString &lintRuleConfigJson,
    const QStringList &disabledLintRules);

bool isEditorCatalogDiagnostic(const quesail::sql::compiler::Diagnostic &d);

struct IsolatedScriptDiagnostics {
  bool ran = false;
  bool metadataUsed = false;
  std::vector<quesail::sql::compiler::Diagnostic> diagnostics;
  std::vector<bool> catalogMarks;
  std::vector<std::pair<std::size_t, quesail::sql::compiler::QuickFix>> quickFixes;
};

IsolatedScriptDiagnostics analyzeIsolatedBrokenScript(
    const std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> &graph,
    std::string_view source,
    quesail::sql::compiler::Dialect dialect,
    quesail::sql::Dialect lexicalKind,
    const quesail::sql::compiler::LanguageOptions &options,
    const quesail::sql::compiler::CatalogSnapshot *catalog,
    std::uint64_t catalogVersion,
    const quesail::sql::compiler::NameResolutionContext &names,
    const quesail::sql::optimizer::LintOptions &lintOpts,
    std::size_t maxDiagnostics);

void mergeIsolatedScriptDiagnostics(
    IsolatedScriptDiagnostics &&isolated,
    std::vector<quesail::sql::compiler::Diagnostic> &diagnostics,
    std::vector<bool> &catalogMarks,
    std::vector<bool> &recoveredMarks,
    std::vector<std::pair<std::size_t, quesail::sql::compiler::QuickFix>> &rawFixes,
    bool &metadataUsed,
    std::size_t maxDiagnostics);

} // namespace quesail::desktop
