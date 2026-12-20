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

} // namespace quesail::desktop
