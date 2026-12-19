#pragma once

#include "quesail/metadata_cache.hpp"
#include "quesail/sql/optimizer/query_graph.hpp"
#include <cstdint>
#include <memory>
#include <string>

namespace quesail::desktop {

std::uint64_t computeEditorCatalogTag(
    const quesail::MetadataSnapshotPtr &snapshot,
    const QVector<quesail::MetadataSnapshotPtr> &related);

std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> ensureEditorQueryGraph(
    std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> graph);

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
    bool computeQuickFixes);

} // namespace quesail::desktop
