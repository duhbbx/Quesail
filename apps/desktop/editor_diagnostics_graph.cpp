#include "editor_diagnostics_graph.hpp"

namespace quesail::desktop {

std::uint64_t computeEditorCatalogTag(
    const quesail::MetadataSnapshotPtr &snapshot,
    const QVector<quesail::MetadataSnapshotPtr> &related) {
  if (!snapshot) return 0;
  std::uint64_t catalogTag = 14695981039346656037ULL;
  const auto mix = [&](std::uint64_t v) {
    catalogTag ^= v;
    catalogTag *= 1099511628211ULL;
  };
  mix(static_cast<std::uint64_t>(snapshot->refreshedMs));
  mix(static_cast<std::uint64_t>(snapshot->objects.size()));
  mix(static_cast<std::uint64_t>(related.size()));
  for (const QChar ch : snapshot->key) mix(static_cast<std::uint64_t>(ch.unicode()));
  for (const auto &relSnap : related) {
    if (relSnap) {
      mix(static_cast<std::uint64_t>(relSnap->refreshedMs));
      mix(static_cast<std::uint64_t>(relSnap->objects.size()));
    }
  }
  return catalogTag == 0 ? 1ULL : catalogTag;
}

std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> ensureEditorQueryGraph(
    std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> graph) {
  if (graph) return graph;
  return std::make_shared<quesail::sql::optimizer::SqlQueryGraph>(
      quesail::sql::optimizer::StatementCompilationCacheConfig{64});
}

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
    bool computeQuickFixes) {
  auto active = ensureEditorQueryGraph(graph);
  return active->analyzeScriptContext(uri, source, dialect, options, catalog,
                                      catalogVersion, names, lintOpts, procedural,
                                      runScriptContext, computeQuickFixes);
}

} // namespace quesail::desktop
