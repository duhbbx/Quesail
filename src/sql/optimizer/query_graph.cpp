#include "quesail/sql/optimizer/query_graph.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include "quesail/sql/optimizer/procedural_flow.hpp"
#include <algorithm>
#include <cctype>
#include <vector>

namespace quesail::sql::optimizer {
namespace {

inline void fnvStep(std::uint64_t &h, unsigned char byte) {
  h ^= byte;
  h *= 1099511628211ULL;
}

inline void fnvU64(std::uint64_t &h, std::uint64_t v) {
  for (int i = 0; i < 8; ++i)
    fnvStep(h, static_cast<unsigned char>((v >> (i * 8)) & 0xffU));
}

inline void fnvStr(std::uint64_t &h, std::string_view s) {
  fnvU64(h, s.size());
  for (unsigned char c : s) fnvStep(h, c);
}

// Compute a normalized semantic fingerprint ignoring whitespace and comments
// so formatting/comment-only edits preserve identical semantic identity.
std::uint64_t semanticTokenFingerprint(std::string_view src) {
  std::uint64_t h = 14695981039346656037ULL;
  std::size_t i = 0;
  while (i < src.size()) {
    const unsigned char c = static_cast<unsigned char>(src[i]);
    if (std::isspace(c)) {
      ++i;
      continue;
    }
    if (c == '-' && i + 1 < src.size() && src[i + 1] == '-') {
      i += 2;
      while (i < src.size() && src[i] != '\n') ++i;
      continue;
    }
    if (c == '/' && i + 1 < src.size() && src[i + 1] == '*') {
      i += 2;
      while (i + 1 < src.size() && !(src[i] == '*' && src[i + 1] == '/')) ++i;
      i = (i + 1 < src.size()) ? i + 2 : src.size();
      continue;
    }
    if (c == '\'' || c == '"' || c == '`') {
      const char quote = static_cast<char>(c);
      fnvStep(h, c);
      ++i;
      while (i < src.size()) {
        const char ch = src[i++];
        fnvStep(h, static_cast<unsigned char>(ch));
        if (ch == quote) {
          if (i < src.size() && src[i] == quote) {
            fnvStep(h, static_cast<unsigned char>(quote));
            ++i;
          } else {
            break;
          }
        }
      }
      fnvStep(h, 0x1e);
      continue;
    }
    if (std::isalnum(c) || c == '_' || c == '$') {
      while (i < src.size()) {
        const unsigned char ch = static_cast<unsigned char>(src[i]);
        if (!std::isalnum(ch) && ch != '_' && ch != '$') break;
        fnvStep(h, static_cast<unsigned char>(std::toupper(ch)));
        ++i;
      }
      fnvStep(h, 0x1f);
      continue;
    }
    fnvStep(h, c);
    fnvStep(h, 0x1d);
    ++i;
  }
  return h;
}

std::uint64_t computeExternalOptionsHash(compiler::Dialect dialect,
                                         const compiler::LanguageOptions &lang,
                                         std::uint64_t catalogVersion,
                                         std::uint64_t workspaceRevision,
                                         const compiler::NameResolutionContext &names,
                                         const LintOptions &lint,
                                         std::uint64_t extraFlags = 0) {
  std::uint64_t h = 14695981039346656037ULL;
  fnvU64(h, extraFlags);
  fnvU64(h, static_cast<std::uint64_t>(dialect));
  fnvU64(h, static_cast<std::uint64_t>(lang.extension));
  fnvU64(h, lang.mysqlNoBackslashEscapes ? 1ULL : 0ULL);
  fnvU64(h, lang.mysqlPipesAsConcat ? 1ULL : 0ULL);
  fnvU64(h, lang.calciteExtensions ? 1ULL : 0ULL);
  fnvU64(h, catalogVersion);
  fnvU64(h, workspaceRevision);
  fnvStr(h, names.database);
  fnvStr(h, names.schema);
  fnvU64(h, lint.enabled ? 1ULL : 0ULL);
  fnvU64(h, lint.respectInlineSuppressions ? 1ULL : 0ULL);
  fnvU64(h, lint.maxDiagnostics);
  std::vector<std::string> disabled(lint.disabledRules.begin(), lint.disabledRules.end());
  std::sort(disabled.begin(), disabled.end());
  fnvU64(h, disabled.size());
  for (const auto &r : disabled) fnvStr(h, r);
  std::vector<std::pair<std::string, LintSeverity>> sev(
      lint.ruleSeverities.begin(), lint.ruleSeverities.end());
  std::sort(sev.begin(), sev.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
  fnvU64(h, sev.size());
  for (const auto &kv : sev) {
    fnvStr(h, kv.first);
    fnvU64(h, static_cast<std::uint64_t>(kv.second));
  }
  return h;
}

} // namespace

SqlQueryGraph::SqlQueryGraph(StatementCompilationCacheConfig cacheConfig)
    : cache_(cacheConfig) {}

void SqlQueryGraph::setDocumentText(std::string uri, std::string text) {
  std::lock_guard<std::mutex> lock(mutex_);
  ++revision_;
  auto &doc = docs_[uri];
  if (doc.uri.empty()) doc.uri = std::move(uri);
  if (doc.text == text && doc.cstRoot) return;
  doc.text = std::move(text);
  doc.inputRev = revision_;
}

void SqlQueryGraph::setDocumentDialect(std::string uri, compiler::Dialect dialect,
                                       compiler::LanguageOptions lang) {
  std::lock_guard<std::mutex> lock(mutex_);
  ++revision_;
  auto &doc = docs_[uri];
  if (doc.uri.empty()) doc.uri = std::move(uri);
  const bool same = (doc.dialect == dialect && doc.langOptions.extension == lang.extension &&
                     doc.langOptions.mysqlNoBackslashEscapes == lang.mysqlNoBackslashEscapes &&
                     doc.langOptions.mysqlPipesAsConcat == lang.mysqlPipesAsConcat &&
                     doc.langOptions.calciteExtensions == lang.calciteExtensions);
  doc.dialect = dialect;
  doc.langOptions = std::move(lang);
  if (!same || !doc.cstRoot) {
    doc.inputRev = revision_;
    doc.dialectRev = revision_;
    doc.cstChangedAt = revision_;
  }
}

void SqlQueryGraph::setCatalogSnapshot(std::uint64_t catalogVersion,
                                       const compiler::CatalogSnapshot *catalog,
                                       compiler::NameResolutionContext names) {
  std::lock_guard<std::mutex> lock(mutex_);
  ++revision_;
  catalogVersion_ = catalogVersion;
  catalog_ = catalog;
  names_ = std::move(names);
  catalogChangedAt_ = revision_;
}

void SqlQueryGraph::setLintOptions(LintOptions opts) {
  std::lock_guard<std::mutex> lock(mutex_);
  ++revision_;
  lintOptions_ = std::move(opts);
  lintOptsChangedAt_ = revision_;
}

std::uint64_t SqlQueryGraph::bumpWorkspaceRevision() {
  std::lock_guard<std::mutex> lock(mutex_);
  ++revision_;
  ++workspaceRevision_;
  workspaceChangedAt_ = revision_;
  return workspaceRevision_;
}

void SqlQueryGraph::setWorkspaceRevision(std::uint64_t rev) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (rev == workspaceRevision_) return;
  ++revision_;
  workspaceRevision_ = rev;
  workspaceChangedAt_ = revision_;
}

std::uint64_t SqlQueryGraph::workspaceRevision() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return workspaceRevision_;
}

void SqlQueryGraph::removeDocument(std::string_view uri) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = docs_.find(std::string(uri));
  if (it != docs_.end()) docs_.erase(it);
}

void SqlQueryGraph::ensureCstLocked(DocumentState &doc) {
  if (doc.cstRoot && doc.cstVerifiedAt >= doc.inputRev) return;
  auto parsed = cst::parseSqlCst(doc.dialect, doc.text, doc.langOptions);
  const std::uint64_t fp = semanticTokenFingerprint(doc.text);
  const bool unchangedSemantics =
      (doc.cstRoot != nullptr && fp == doc.lastSemanticFingerprint &&
       doc.dialectRev <= doc.cstVerifiedAt);
  doc.cstRoot = parsed.green;
  doc.cstVerifiedAt = revision_;
  if (unchangedSemantics) {
    ++stats_.cstEarlyCutoffs;
  } else {
    doc.lastSemanticFingerprint = fp;
    doc.cstChangedAt = revision_;
    ++stats_.cstRecomputes;
  }
}

void SqlQueryGraph::ensureAnalysisLocked(DocumentState &doc) {
  ensureCstLocked(doc);
  const std::uint64_t depRev = std::max(
      doc.cstChangedAt,
      std::max(catalogChangedAt_, std::max(lintOptsChangedAt_, workspaceChangedAt_)));
  if (doc.diagVerifiedAt >= depRev && !doc.text.empty()) {
    ++stats_.lintEarlyCutoffs;
    return;
  }
  if (doc.diagVerifiedAt >= depRev && doc.cachedAnalysis.totalStatements == 0 && doc.text.empty()) {
    ++stats_.lintEarlyCutoffs;
    return;
  }
  doc.cachedAnalysis = cache_.analyzeScript(
      doc.cstRoot, doc.text, doc.dialect, doc.langOptions, catalog_, catalogVersion_,
      names_, lintOptions_, doc.uri.empty() ? std::string_view("<graph>") : std::string_view(doc.uri));
  doc.diagVerifiedAt = revision_;
  doc.inlayVerifiedAt = revision_;
  ++stats_.compileRecomputes;
  ++stats_.lintRecomputes;
}

std::shared_ptr<const cst::GreenNode> SqlQueryGraph::parseCst(const std::string &uri) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = docs_.find(uri);
  if (it == docs_.end()) return nullptr;
  ensureCstLocked(it->second);
  return it->second.cstRoot;
}

std::shared_ptr<const cst::GreenNode> SqlQueryGraph::cachedCst(
    const std::string &uri,
    std::string_view expectedText,
    compiler::Dialect dialect,
    const compiler::LanguageOptions &lang) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = docs_.find(uri);
  if (it == docs_.end()) return nullptr;
  const auto &doc = it->second;
  if (!doc.cstRoot || doc.text != expectedText || doc.dialect != dialect ||
      doc.langOptions.extension != lang.extension) {
    return nullptr;
  }
  return doc.cstRoot;
}

void SqlQueryGraph::storeExternalCst(
    const std::string &uri,
    const std::shared_ptr<const cst::GreenNode> &greenRoot,
    std::string_view text,
    compiler::Dialect dialect,
    const compiler::LanguageOptions &lang) {
  if (uri.empty() || !greenRoot) return;
  std::lock_guard<std::mutex> lock(mutex_);
  ++revision_;
  auto &doc = docs_[uri];
  if (doc.uri.empty()) doc.uri = uri;
  const std::uint64_t fp = semanticTokenFingerprint(text);
  const bool sameSem = (doc.cstRoot != nullptr && fp == doc.lastSemanticFingerprint &&
                        doc.dialect == dialect && doc.langOptions.extension == lang.extension);
  doc.text.assign(text.data(), text.size());
  doc.dialect = dialect;
  doc.langOptions = lang;
  doc.cstRoot = greenRoot;
  doc.cstVerifiedAt = revision_;
  if (!sameSem) {
    doc.lastSemanticFingerprint = fp;
    doc.cstChangedAt = revision_;
  }
}

std::vector<compiler::Diagnostic> SqlQueryGraph::diagnostics(const std::string &uri) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = docs_.find(uri);
  if (it == docs_.end()) return {};
  ensureAnalysisLocked(it->second);
  return it->second.cachedAnalysis.diagnostics;
}

std::vector<compiler::SqlInlayHint> SqlQueryGraph::inlayHints(const std::string &uri) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = docs_.find(uri);
  if (it == docs_.end()) return {};
  ensureAnalysisLocked(it->second);
  return it->second.cachedAnalysis.inlayHints;
}

ScriptCacheAnalysis SqlQueryGraph::analyzeWithExternalCst(
    const std::string &uri,
    const std::shared_ptr<const cst::GreenNode> &greenRoot,
    std::string_view text,
    compiler::Dialect dialect,
    const compiler::LanguageOptions &lang,
    const compiler::CatalogSnapshot *catalog,
    std::uint64_t catalogVersion,
    const compiler::NameResolutionContext &names,
    const LintOptions &lintOpts) {
  std::lock_guard<std::mutex> lock(mutex_);
  ++revision_;
  auto &doc = docs_[uri];
  if (doc.uri.empty()) doc.uri = uri;
  const std::uint64_t fp = semanticTokenFingerprint(text);
  const std::uint64_t optHash =
      computeExternalOptionsHash(dialect, lang, catalogVersion, workspaceRevision_, names, lintOpts);
  const bool earlyCutoff =
      (doc.cstRoot != nullptr && doc.diagVerifiedAt > 0 &&
       fp == doc.lastSemanticFingerprint && optHash == doc.lastExternalOptionsHash);
  doc.text.assign(text.data(), text.size());
  doc.dialect = dialect;
  doc.langOptions = lang;
  doc.cstRoot = greenRoot;
  doc.cstVerifiedAt = revision_;
  if (earlyCutoff) {
    ++stats_.cstEarlyCutoffs;
    ++stats_.lintEarlyCutoffs;
    ScriptCacheAnalysis out = doc.cachedAnalysis;
    out.usedEarlyCutoff = true;
    return out;
  }
  doc.lastSemanticFingerprint = fp;
  doc.lastExternalOptionsHash = optHash;
  doc.cstChangedAt = revision_;
  ++stats_.cstRecomputes;
  doc.cachedAnalysis = cache_.analyzeScript(
      greenRoot, text, dialect, lang, catalog, catalogVersion, names, lintOpts, uri);
  doc.diagVerifiedAt = revision_;
  doc.inlayVerifiedAt = revision_;
  ++stats_.compileRecomputes;
  ++stats_.lintRecomputes;
  return doc.cachedAnalysis;
}

std::shared_ptr<const CachedStatementAnalysis> SqlQueryGraph::analyzeSingleStatement(
    std::string_view statementText,
    compiler::Dialect dialect,
    const compiler::LanguageOptions &lang,
    const compiler::CatalogSnapshot *catalog,
    std::uint64_t catalogVersion,
    const compiler::NameResolutionContext &names,
    const LintOptions &lintOpts,
    std::uint64_t prefixStateHash,
    bool computeInlayHints,
    bool computeQuickFixes,
    std::string_view file) {
  const auto before = cache_.stats();
  auto res = cache_.analyzeSingleStatement(
      statementText, dialect, lang, catalog, catalogVersion, names, lintOpts,
      prefixStateHash, computeInlayHints, computeQuickFixes, file);
  const auto after = cache_.stats();
  std::lock_guard<std::mutex> lock(mutex_);
  ++revision_;
  if (after.hits > before.hits) {
    ++stats_.lintEarlyCutoffs;
  } else {
    ++stats_.compileRecomputes;
    ++stats_.lintRecomputes;
  }
  return res;
}

CachedScriptContextAnalysis SqlQueryGraph::analyzeScriptContext(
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
    bool computeQuickFixes) {
  const std::uint64_t fp = semanticTokenFingerprint(text);
  const std::uint64_t flags = (procedural ? 1ULL : 0ULL) |
                              (runScriptContext ? 2ULL : 0ULL) |
                              (computeQuickFixes ? 4ULL : 0ULL);
  std::uint64_t optHash = 0;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    optHash = computeExternalOptionsHash(dialect, lang, catalogVersion, workspaceRevision_,
                                         names, lintOpts, flags);
    if (!uri.empty()) {
      auto it = docs_.find(uri);
      if (it != docs_.end() && it->second.scriptCtxVerifiedAt > 0 &&
          it->second.scriptCtxFingerprint == fp && it->second.scriptCtxOptionsHash == optHash) {
        ++stats_.cstEarlyCutoffs;
        ++stats_.lintEarlyCutoffs;
        CachedScriptContextAnalysis hit = it->second.cachedScriptContext;
        hit.usedEarlyCutoff = true;
        return hit;
      }
    }
  }

  // Compute outside mutex so concurrent readers (completion, inlay hints) stay lock-free.
  CachedScriptContextAnalysis out;
  const std::string source(text);
  compiler::LanguageOptions workLang = lang;
  workLang.shouldStop = {};

  auto appendUnique = [&](std::vector<compiler::Diagnostic> &dest,
                          std::vector<compiler::Diagnostic> incoming) {
    for (auto &d : incoming) {
      if (dest.size() >= workLang.limits.diagnostics) break;
      const bool dup = std::any_of(dest.begin(), dest.end(), [&](const auto &old) {
        return old.code == d.code && old.ruleId == d.ruleId &&
               old.range.begin == d.range.begin && old.range.end == d.range.end &&
               old.message == d.message;
      });
      if (!dup) dest.push_back(std::move(d));
    }
  };

  const auto cstParsed = cst::parseSqlCst(dialect, source, workLang);
  if (runScriptContext) {
    compiler::NameResolutionContext scope = names;
    scope.dialect = dialect;
    scope.sqlServerScalarsComplete = dialect == compiler::Dialect::SQLServer;
    const auto procScope = scope;
    auto checked = compiler::checkSqlScript(
        dialect, source, workLang, catalog, std::move(scope),
        [&](const compiler::ModelProgram &model, std::size_t base) {
          out.observedModels.emplace_back(
              base, std::make_shared<const compiler::ModelProgram>(model));
        });
    out.diagnostics = std::move(checked.diagnostics);
    out.diagnostics.insert(out.diagnostics.end(), checked.runtimeDiagnostics.begin(),
                           checked.runtimeDiagnostics.end());
    out.metadataUsed = checked.metadataUsed;
    if (lintOpts.enabled && procedural) {
      appendUnique(out.diagnostics,
                   analyzeProceduralSql(dialect, source, workLang, catalog, procScope, lintOpts));
    }
    auto comp = compiler::compile(dialect, source, workLang, catalog, names,
                                  uri.empty() ? "<script-ctx>" : uri);
    out.compilation = std::shared_ptr<const compiler::Compilation>(std::move(comp));
  } else {
    auto comp = compiler::compile(dialect, source, workLang, catalog, names,
                                  uri.empty() ? "<script-ctx>" : uri);
    if (comp) {
      out.diagnostics = comp->diagnostics;
    }
    out.compilation = std::shared_ptr<const compiler::Compilation>(std::move(comp));
  }

  if (out.compilation && out.compilation->syntaxValid) {
    if (computeQuickFixes) {
      out.quickFixes = compiler::computeSqlQuickFixes(
          dialect, source, *out.compilation, catalog, names, std::string::npos);
    }
    if (lintOpts.enabled) {
      appendUnique(out.diagnostics,
                   lintSql(dialect, source, *out.compilation, catalog, names, lintOpts));
    }
  }

  {
    std::lock_guard<std::mutex> lock(mutex_);
    ++revision_;
    ++stats_.cstRecomputes;
    ++stats_.compileRecomputes;
    ++stats_.lintRecomputes;
    if (!uri.empty()) {
      auto &doc = docs_[uri];
      if (doc.uri.empty()) doc.uri = uri;
      doc.text = source;
      doc.dialect = dialect;
      doc.langOptions = lang;
      if (cstParsed.green) {
        doc.cstRoot = cstParsed.green;
        doc.cstVerifiedAt = revision_;
        doc.lastSemanticFingerprint = fp;
      }
      doc.scriptCtxFingerprint = fp;
      doc.scriptCtxOptionsHash = optHash;
      doc.scriptCtxVerifiedAt = revision_;
      doc.cachedScriptContext = out;
    }
  }
  return out;
}

QueryGraphStats SqlQueryGraph::stats() const {
  std::lock_guard<std::mutex> lock(mutex_);
  QueryGraphStats out = stats_;
  out.revision = revision_;
  return out;
}

} // namespace quesail::sql::optimizer
