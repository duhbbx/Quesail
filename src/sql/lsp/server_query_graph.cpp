#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/outline.hpp"
#include "quesail/sql/cst/green_cache.hpp"
#include "quesail/sql/optimizer/query_graph.hpp"
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>

namespace quesail::sql::lsp::detail {

optimizer::CancelToken beginLspDocumentEpoch(
    optimizer::SqlQueryGraph &graph,
    const std::string &uri) {
  return graph.beginEpoch(uri);
}

void cancelLspDocumentEpoch(
    optimizer::SqlQueryGraph &graph,
    const std::string &uri) {
  graph.cancelActiveEpoch(uri);
}

cst::BlockCstReuseStats applyLspIncrementalEdit(
    optimizer::SqlQueryGraph &graph,
    const std::string &uri,
    compiler::Dialect dialect,
    const compiler::LanguageOptions &lang,
    std::string_view oldText,
    std::size_t oldBegin,
    std::size_t oldEnd,
    std::string_view replacement) {
  graph.setDocumentDialect(uri, dialect, lang);
  graph.setDocumentText(uri, std::string(oldText));
  return graph.applyIncrementalEdit(uri, oldBegin, oldEnd, replacement);
}

cst::BlockCstReuseStats applyLspFullTextEdit(
    optimizer::SqlQueryGraph &graph,
    const std::string &uri,
    compiler::Dialect dialect,
    const compiler::LanguageOptions &lang,
    std::string_view oldText,
    std::string_view newText) {
  graph.setDocumentDialect(uri, dialect, lang);
  graph.setDocumentText(uri, std::string(oldText));
  const cst::CstEditRange diff = cst::computeMinimalEditRange(oldText, newText);
  return graph.applyIncrementalEdit(uri, diff.oldBegin, diff.oldEnd, diff.replacement);
}

void removeLspDocumentFromGraph(
    optimizer::SqlQueryGraph &graph,
    const std::string &uri) {
  graph.cancelActiveEpoch(uri);
  graph.removeDocument(uri);
}

std::shared_ptr<compiler::Compilation> ensureLspDocumentCompilation(
    const optimizer::SqlQueryGraph &graph,
    const std::string &uri,
    compiler::Dialect dialect,
    const std::string &text,
    const compiler::LanguageOptions &lang,
    const compiler::CatalogSnapshot *catalog,
    const compiler::NameResolutionContext &names) {
  if (auto cached = graph.cachedCompilation(uri);
      cached && cached->source.text() == text) {
    return std::const_pointer_cast<compiler::Compilation>(std::move(cached));
  }
  compiler::LanguageOptions workLang = lang;
  if (graph.preferCstDirectModelLowering()) workLang.cstDirectModelLowering = true;
  return std::shared_ptr<compiler::Compilation>(
      compiler::compile(dialect, text, workLang, catalog, names, uri));
}

compiler::SqlOutline resolveLspDocumentOutline(
    optimizer::SqlQueryGraph &graph,
    const std::string &uri,
    compiler::Dialect dialect,
    const std::string &text,
    const compiler::LanguageOptions &lang) {
  if (auto cached = graph.cachedOutline(uri)) {
    return *cached;
  }
  compiler::SqlOutline outline = compiler::outlineSql(dialect, text, lang);
  graph.storeOutline(uri, outline, text, dialect, lang);
  return outline;
}

} // namespace quesail::sql::lsp::detail
