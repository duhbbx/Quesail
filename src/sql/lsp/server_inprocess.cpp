// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/lsp/server.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/compiler/formatter_v16.hpp"
#include "quesail/sql/compiler/overlay_catalog.hpp"
#include "quesail/sql/compiler/quick_fix.hpp"
#include "quesail/sql/compiler/refinement_type_analysis.hpp"
#include "quesail/sql/compiler/symbol_info.hpp"
#include "quesail/sql/cst/editor.hpp"
#include "quesail/sql/cst/formatter.hpp"
#include "quesail/sql/optimizer/dag_extractor.hpp"
#include "quesail/sql/optimizer/egglog_lattice.hpp"
#include "quesail/sql/optimizer/explain_feedback.hpp"
#include "quesail/sql/optimizer/lint_cst_rules.hpp"
#include "quesail/sql/optimizer/rel_egraph.hpp"
#include "quesail/sql/optimizer/rex_lowering.hpp"
#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace quesail::sql::compiler {
void ensureDefaultBuiltinCompletionContributorsRegistered();
} // namespace quesail::sql::compiler

namespace quesail::sql::lsp {
namespace detail {
void cancelLspDocumentEpoch(optimizer::SqlQueryGraph &, const std::string &);
cst::BlockCstReuseStats applyLspIncrementalEdit(optimizer::SqlQueryGraph &,
                                                const std::string &,
                                                compiler::Dialect,
                                                const compiler::LanguageOptions &,
                                                std::string_view,
                                                std::size_t,
                                                std::size_t,
                                                std::string_view);
cst::BlockCstReuseStats applyLspFullTextEdit(optimizer::SqlQueryGraph &,
                                             const std::string &,
                                             compiler::Dialect,
                                             const compiler::LanguageOptions &,
                                             std::string_view,
                                             std::string_view);
void removeLspDocumentFromGraph(optimizer::SqlQueryGraph &, const std::string &);
compiler::OverlayCatalog buildDocumentOverlayCatalog(const compiler::CatalogSnapshot &,
                                                     compiler::DialectProfile,
                                                     std::string_view,
                                                     std::size_t);
void augmentCompletionsV16(compiler::DialectProfile,
                           std::string_view,
                           std::size_t,
                           const compiler::CatalogSnapshot &,
                           const compiler::NameResolutionContext &,
                           compiler::CompletionResult &);
void augmentDiagnosticsAndHintsV16(compiler::DialectProfile,
                                   std::string_view,
                                   const compiler::CatalogSnapshot &,
                                   const compiler::NameResolutionContext &,
                                   LspDiagnosticsBundle &,
                                   std::unordered_set<std::string> &);
} // namespace detail

namespace {

constexpr std::size_t kMaxAdvisorInputBytes = 512u * 1024u;
constexpr std::size_t kMaxAdvisorSuggestions = 64u;

std::string toAsciiLower(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char ch : s) {
    out.push_back(static_cast<char>(std::tolower(ch)));
  }
  return out;
}

bool textMayContainDdl(std::string_view s) {
  if (s.size() < 6) return false;
  return toAsciiLower(s).find("create") != std::string::npos;
}

bool isIdentByte(unsigned char ch) noexcept {
  return std::isalnum(ch) != 0 || ch == '_' || ch == '$';
}

std::string identifierAtOffset(std::string_view text, std::size_t offset) {
  if (text.empty()) return {};
  std::size_t pos = std::min(offset, text.size());
  if (pos == text.size() || !isIdentByte(static_cast<unsigned char>(text[pos]))) {
    if (pos == 0 || !isIdentByte(static_cast<unsigned char>(text[pos - 1]))) {
      return {};
    }
    --pos;
  }
  std::size_t begin = pos;
  while (begin > 0 && isIdentByte(static_cast<unsigned char>(text[begin - 1]))) {
    --begin;
  }
  std::size_t end = pos + 1;
  while (end < text.size() && isIdentByte(static_cast<unsigned char>(text[end]))) {
    ++end;
  }
  return std::string(text.substr(begin, end - begin));
}

bool isCommentOnlyReplacement(std::string_view repl) noexcept {
  std::size_t i = 0;
  while (i < repl.size() &&
         (repl[i] == ' ' || repl[i] == '\t' || repl[i] == '\r' || repl[i] == '\n')) {
    ++i;
  }
  return i + 1 < repl.size() && repl[i] == '/' && repl[i + 1] == '*';
}

std::string quickFixDedupKey(const compiler::QuickFix &qf) {
  std::string key = qf.id;
  key.push_back('|');
  key += qf.title;
  for (const auto &ed : qf.edits) {
    key.push_back('|');
    key += std::to_string(ed.range.begin);
    key.push_back(':');
    key += std::to_string(ed.range.end);
    key.push_back('=');
    key += ed.replacement;
  }
  return key;
}

void appendUniqueQuickFix(std::vector<compiler::QuickFix> &out,
                          std::unordered_set<std::string> &seen,
                          compiler::QuickFix qf) {
  if (qf.edits.empty() && qf.title.empty()) return;
  if (seen.insert(quickFixDedupKey(qf)).second) {
    out.push_back(std::move(qf));
  }
}

std::string applyTextEditsDescending(std::string base,
                                     std::vector<compiler::TextEdit> edits) {
  std::sort(edits.begin(), edits.end(),
            [](const compiler::TextEdit &a, const compiler::TextEdit &b) {
              if (a.range.begin != b.range.begin) return a.range.begin > b.range.begin;
              return a.range.end > b.range.end;
            });
  for (const auto &ed : edits) {
    if (ed.range.begin > ed.range.end || ed.range.end > base.size()) continue;
    base.replace(ed.range.begin, ed.range.end - ed.range.begin, ed.replacement);
  }
  return base;
}

compiler::NameResolutionContext namesForDialect(const compiler::NameResolutionContext &base,
                                                compiler::Dialect dialect) {
  compiler::NameResolutionContext copy = base;
  copy.dialect = dialect;
  return copy;
}

std::string formatHoverMarkdown(const compiler::SymbolInfo &info) {
  std::string md;
  if (!info.qualifiedName.empty()) {
    md += "`" + info.qualifiedName + "`";
  } else if (!info.name.empty()) {
    md += "`" + info.name + "`";
  }
  if (!info.typeName.empty()) {
    md += " : `" + info.typeName + "`";
  }
  if (!info.detail.empty()) {
    md += (md.empty() ? "" : "\n\n") + info.detail;
  }
  if (!info.documentation.empty()) {
    md += (md.empty() ? "" : "\n\n") + info.documentation;
  }
  return md;
}

} // namespace

void SqlLspServer::openOrUpdateDocument(std::string uri,
                                        compiler::Dialect dialect,
                                        int version,
                                        std::string text) {
  if (uri.empty()) return;

  bool ddlChanged = textMayContainDdl(text);
  auto it = documents_.find(uri);
  if (it == documents_.end()) {
    OpenDocument doc;
    doc.uri = uri;
    doc.dialect = dialect;
    doc.version = version;
    doc.text = std::move(text);
    doc.cstSession = std::make_unique<cst::IncrementalCstSession>(
        doc.dialect, doc.text, options_.language);
    doc.lastCstStats = doc.cstSession->lastStats();
    it = documents_.emplace(std::move(uri), std::move(doc)).first;
  } else {
    OpenDocument &doc = it->second;
    ddlChanged = ddlChanged || textMayContainDdl(doc.text);
    detail::cancelLspDocumentEpoch(queryGraph_, doc.uri);
    const bool dialectChanged = doc.dialect != dialect;
    if (!dialectChanged && doc.cstSession) {
      detail::applyLspFullTextEdit(queryGraph_, doc.uri, dialect,
                                   options_.language, doc.text, text);
      doc.text = std::move(text);
      doc.cstSession->reset(doc.text);
      doc.lastCstStats = doc.cstSession->lastStats();
    } else {
      doc.dialect = dialect;
      doc.text = std::move(text);
      doc.cstSession = std::make_unique<cst::IncrementalCstSession>(
          doc.dialect, doc.text, options_.language);
      doc.lastCstStats = doc.cstSession->lastStats();
    }
    doc.version = version;
  }

  if (ddlChanged) {
    rebuildEffectiveCatalog();
  }
  reanalyzeDocument(it->second, /*cstAlreadyUpdated=*/true);
}

bool SqlLspServer::applyIncrementalEdit(std::string_view uri,
                                        std::size_t byteBegin,
                                        std::size_t byteEnd,
                                        std::string_view replacement,
                                        int version) {
  const auto it = documents_.find(std::string(uri));
  if (it == documents_.end()) return false;

  OpenDocument &doc = it->second;
  const std::size_t len = doc.text.size();
  const std::size_t clampedBegin = std::min(byteBegin, len);
  const std::size_t clampedEnd = std::min(std::max(clampedBegin, byteEnd), len);
  const bool hadDdl = textMayContainDdl(doc.text);

  doc.version = version;
  bool cstUpdated = false;
  if (!doc.cstSession) {
    doc.cstSession = std::make_unique<cst::IncrementalCstSession>(
        doc.dialect, doc.text, options_.language);
  }

  detail::cancelLspDocumentEpoch(queryGraph_, doc.uri);
  detail::applyLspIncrementalEdit(queryGraph_, doc.uri, doc.dialect,
                                  options_.language, doc.text,
                                  clampedBegin, clampedEnd, replacement);
  doc.text.replace(clampedBegin, clampedEnd - clampedBegin, replacement);
  doc.lastCstStats = doc.cstSession->applyEdit(cst::TextChange{
      compiler::SourceRange{clampedBegin, clampedEnd},
      std::string(replacement)});
  cstUpdated = true;

  if (hadDdl || textMayContainDdl(doc.text)) {
    rebuildEffectiveCatalog();
  }
  reanalyzeDocument(doc, cstUpdated);
  return true;
}

void SqlLspServer::closeDocument(std::string_view uri) {
  const std::string key(uri);
  const auto it = documents_.find(key);
  if (it == documents_.end()) return;

  const bool hadDdl = textMayContainDdl(it->second.text);
  documents_.erase(it);
  detail::removeLspDocumentFromGraph(queryGraph_, key);
  workspaceIndex_.removeDocument(key);
  if (hadDdl) {
    rebuildEffectiveCatalog();
  }
}

compiler::CompletionResult SqlLspServer::completeAt(
    std::string_view uri,
    std::size_t byteOffset,
    const compiler::CompletionOptions &opts) const {
  const auto it = documents_.find(std::string(uri));
  if (it == documents_.end()) return {};

  compiler::ensureDefaultBuiltinCompletionContributorsRegistered();

  const OpenDocument &doc = it->second;
  compiler::CompletionOptions effective = opts;
  effective.language = options_.language;
  if (doc.cstSession && doc.cstSession->greenRoot()) {
    if (!effective.cachedCstRoot) {
      effective.cachedCstRoot = doc.cstSession->greenRoot();
    }
    if (!effective.cachedCst) {
      effective.cachedCst = doc.cstSession->greenRoot();
      effective.cachedCstSource = doc.text;
    }
  }

  const std::size_t clampedOffset = std::min(byteOffset, doc.text.size());
  const compiler::DialectProfile profile{doc.dialect, options_.language.extension};
  const auto names = namesForDialect(options_.names, doc.dialect);
  const auto overlay = detail::buildDocumentOverlayCatalog(
      effectiveCatalog_, profile, doc.text, clampedOffset);
  compiler::CompletionResult result = compiler::completeSql(
      doc.dialect, doc.text, clampedOffset, &overlay, names, std::move(effective));
  detail::augmentCompletionsV16(profile, doc.text, clampedOffset, overlay, names, result);
  return result;
}

LspHoverInfo SqlLspServer::hoverAt(std::string_view uri,
                                   std::size_t byteOffset) const {
  LspHoverInfo out;
  const auto it = documents_.find(std::string(uri));
  if (it == documents_.end()) return out;

  const OpenDocument &doc = it->second;
  const auto &comp = ensureCompilation(doc);
  if (!comp) return out;

  const std::size_t clampedOffset = std::min(byteOffset, doc.text.size());
  const auto info = compiler::inspectSqlSymbol(
      doc.dialect, doc.text, *comp, &effectiveCatalog_,
      namesForDialect(options_.names, doc.dialect), clampedOffset);
  if (info.kind == compiler::SqlSymbolKind::None && info.detail.empty()) {
    return out;
  }

  out.found = true;
  out.range = info.symbolRange;
  out.symbolName = !info.qualifiedName.empty() ? info.qualifiedName : info.name;
  out.inferredType = info.typeName;
  out.markdown = formatHoverMarkdown(info);
  return out;
}

std::optional<LspLocation> SqlLspServer::definitionAt(
    std::string_view uri,
    std::size_t byteOffset) const {
  const auto it = documents_.find(std::string(uri));
  if (it == documents_.end()) return std::nullopt;

  const OpenDocument &doc = it->second;
  const std::size_t clampedOffset = std::min(byteOffset, doc.text.size());
  const auto names = namesForDialect(options_.names, doc.dialect);

  std::string lookupName;
  if (ensureCompilation(doc)) {
    const auto info = compiler::inspectSqlSymbolInScript(
        doc.dialect, doc.text, options_.language, &effectiveCatalog_,
        names, clampedOffset);
    if (info.canJumpToDefinition &&
        info.definitionRange.end > info.definitionRange.begin &&
        info.definitionRange.end <= doc.text.size()) {
      return LspLocation{doc.uri,
                         info.definitionRange,
                         !info.name.empty() ? info.name : info.qualifiedName,
                         false};
    }
    lookupName = info.name;
  }

  if (lookupName.empty()) {
    lookupName = identifierAtOffset(doc.text, clampedOffset);
  }
  if (lookupName.empty()) return std::nullopt;

  const auto hits = workspaceIndex_.findUsages(lookupName);
  for (const auto &hit : hits) {
    if (hit.role == compiler::WorkspaceRefRole::DdlDefinition ||
        hit.role == compiler::WorkspaceRefRole::ViewDependency) {
      return LspLocation{hit.uri, hit.range, lookupName, true};
    }
  }
  return std::nullopt;
}

LspDiagnosticsBundle SqlLspServer::diagnosticsAndFixes(
    std::string_view uri,
    bool includeAdvisorAntiPatterns) const {
  LspDiagnosticsBundle bundle;
  const auto it = documents_.find(std::string(uri));
  if (it == documents_.end()) return bundle;

  const OpenDocument &doc = it->second;
  bundle.diagnostics = doc.diagnostics;
  bundle.inlayHints = doc.inlayHints;

  std::unordered_set<std::string> seenFixes;
  for (const auto &diag : doc.diagnostics) {
    for (const auto &qf : diag.quickFixes) {
      appendUniqueQuickFix(bundle.quickFixes, seenFixes, qf);
    }
  }

  if (doc.cstSession && doc.cstSession->greenRoot()) {
    try {
      for (const auto &qf : optimizer::computeCstLintQuickFixes(
               *doc.cstSession->greenRoot(), doc.text, options_.lintOptions)) {
        appendUniqueQuickFix(bundle.quickFixes, seenFixes, qf);
      }
    } catch (const std::exception &) {
      // Keep diagnostics resilient against malformed CST edge cases.
    } catch (...) {
      // Unexpected non-std exception during CST quick-fix pass.
    }
  }

  if (ensureCompilation(doc)) {
    try {
      for (const auto &qf : compiler::computeSqlQuickFixes(
               doc.dialect, doc.text, *doc.compilation, &effectiveCatalog_,
               namesForDialect(options_.names, doc.dialect),
               std::string::npos)) {
        appendUniqueQuickFix(bundle.quickFixes, seenFixes, qf);
      }
    } catch (const std::exception &) {
      // Non-fatal semantic quick-fix failure.
    } catch (...) {
      // Unexpected non-std exception during semantic quick-fix pass.
    }

    if (doc.compilation->ok()) {
      try {
        std::unordered_set<std::string> seenRefinementDiags;
        for (const auto &existing : bundle.diagnostics) {
          if (existing.ruleId.rfind("refinement.", 0) == 0) {
            seenRefinementDiags.insert(
                existing.ruleId + "|" + std::to_string(existing.range.begin) +
                ":" + std::to_string(existing.range.end));
          }
        }
        const auto refined = compiler::analyzeRefinementTypes(
            doc.compilation->model, &effectiveCatalog_, doc.text);
        for (const auto &issue : refined.issues) {
          compiler::Diagnostic diag;
          diag.code = compiler::DiagnosticCode::InvalidQueryShape;
          diag.range = issue.range;
          diag.severity = issue.severity;
          diag.ruleId = issue.ruleId;
          diag.message = issue.message;
          if (issue.suggestedFix) {
            compiler::QuickFix qf;
            qf.id = issue.ruleId;
            qf.title = issue.fixTitle.empty() ? issue.ruleId : issue.fixTitle;
            qf.isPreferred = (issue.severity == compiler::DiagnosticSeverity::Warning);
            qf.edits.push_back(*issue.suggestedFix);
            diag.quickFixes.push_back(qf);
            appendUniqueQuickFix(bundle.quickFixes, seenFixes, std::move(qf));
          }
          const std::string diagKey =
              diag.ruleId + "|" + std::to_string(diag.range.begin) +
              ":" + std::to_string(diag.range.end);
          if (seenRefinementDiags.insert(diagKey).second) {
            bundle.diagnostics.push_back(std::move(diag));
          }
        }
      } catch (const std::exception &) {
        // Refinement-type analysis must never abort diagnostics.
      } catch (...) {
        // Unexpected non-std exception during refinement-type analysis.
      }
    }
  }

  if (includeAdvisorAntiPatterns && !doc.text.empty() &&
      doc.text.size() <= kMaxAdvisorInputBytes) {
    try {
      std::vector<optimizer::RewritePatchSuggestion> patches;
      if (doc.cstSession && doc.cstSession->greenRoot()) {
        patches = optimizer::detectSqlAntiPatterns(
            *doc.cstSession->greenRoot(), doc.text, doc.dialect, &effectiveCatalog_);
      } else {
        patches = optimizer::detectSqlAntiPatterns(
            doc.dialect, doc.text, &effectiveCatalog_);
      }

      std::size_t added = 0;
      for (const auto &patch : patches) {
        if (added >= kMaxAdvisorSuggestions) break;
        if (patch.byteBegin > patch.byteEnd || patch.byteEnd > doc.text.size()) {
          continue;
        }
        compiler::Diagnostic diag;
        diag.code = compiler::DiagnosticCode::InvalidQueryShape;
        diag.range = compiler::SourceRange{patch.byteBegin, patch.byteEnd};
        diag.severity = patch.safeAutoFix
                            ? compiler::DiagnosticSeverity::Hint
                            : compiler::DiagnosticSeverity::Info;
        diag.ruleId = patch.ruleCode.empty()
                          ? std::string("advisor.anti_pattern")
                          : ("advisor." + patch.ruleCode);
        diag.message = patch.title;
        if (!patch.rationale.empty()) {
          diag.message += diag.message.empty() ? patch.rationale
                                               : (": " + patch.rationale);
        }

        const bool hasReplacement =
            !patch.replacementSql.empty() &&
            patch.replacementSql != patch.originalText &&
            patch.byteEnd > patch.byteBegin &&
            !isCommentOnlyReplacement(patch.replacementSql);
        if (hasReplacement) {
          compiler::QuickFix qf;
          qf.id = diag.ruleId;
          qf.title = patch.title.empty() ? diag.ruleId : patch.title;
          qf.isPreferred = patch.safeAutoFix;
          qf.edits.push_back(compiler::TextEdit{diag.range, patch.replacementSql});
          diag.quickFixes.push_back(qf);
          appendUniqueQuickFix(bundle.quickFixes, seenFixes, std::move(qf));
        }

        bundle.diagnostics.push_back(std::move(diag));
        ++added;
      }
    } catch (const std::exception &) {
      // Advisor anti-pattern pass must never abort diagnostics.
    } catch (...) {
      // Unexpected non-std exception during advisor anti-pattern pass.
    }

    if (ensureCompilation(doc) && doc.compilation->ok()) {
      try {
        optimizer::LogicalPlan plan =
            optimizer::buildLogicalPlan(doc.compilation->model);
        if (plan.root != 0) {
          optimizer::lowerAllRelExpressionsToRex(plan, 8192, false, true);
          optimizer::RelEGraph eg;
          const optimizer::EClassId rootClass =
              eg.addPlan(plan, plan.root, &effectiveCatalog_);
          if (rootClass != optimizer::kInvalidEClass) {
            optimizer::RelEGraphLimits relLimits;
            relLimits.maxIterations = 4;
            relLimits.maxENodes = 256;
            relLimits.maxEClasses = 128;
            (void)eg.saturate(relLimits);

            optimizer::EgglogEngine engine(eg, &effectiveCatalog_);
            optimizer::EgglogLimits eggLimits;
            eggLimits.maxIterations = 4;
            eggLimits.maxFacts = 1024;
            eggLimits.maxDerivedNodes = 128;
            const optimizer::EgglogFixpointReport eggReport =
                engine.runFixpoint(rootClass, eggLimits);

            if (eggReport.emptyClassesDetected > 0) {
              compiler::Diagnostic diag;
              diag.code = compiler::DiagnosticCode::InvalidQueryShape;
              diag.range = compiler::SourceRange{0, doc.text.size()};
              diag.severity = compiler::DiagnosticSeverity::Warning;
              diag.ruleId = "egglog.empty_predicate";
              diag.message =
                  "Contradictory predicate always evaluates to an empty result set";
              bundle.diagnostics.push_back(std::move(diag));
            }
            if (eggReport.redundantDistinctsEliminated > 0 ||
                eggReport.redundantGroupByKeysDetected > 0) {
              compiler::Diagnostic diag;
              diag.code = compiler::DiagnosticCode::InvalidQueryShape;
              diag.range = compiler::SourceRange{0, doc.text.size()};
              diag.severity = compiler::DiagnosticSeverity::Hint;
              diag.ruleId = "egglog.redundant_distinct_or_groupby";
              diag.message =
                  "Redundant DISTINCT or GROUP BY key detected via functional dependencies";
              bundle.diagnostics.push_back(std::move(diag));
            }
          }
        }
      } catch (const std::exception &) {
        // Egglog lattice diagnostics must never abort diagnostics.
      } catch (...) {
        // Unexpected non-std exception during egglog lattice pass.
      }
    }

    try {
      const auto dagRes = optimizer::extractDagWithCtesForSql(
          compiler::DialectProfile{doc.dialect, options_.language.extension},
          doc.text,
          &effectiveCatalog_);
      if (!dagRes.rewrittenWithCteSql.empty() &&
          dagRes.rewrittenWithCteSql != doc.text &&
          dagRes.savingRatio >= 0.10) {
        compiler::Diagnostic diag;
        diag.code = compiler::DiagnosticCode::InvalidQueryShape;
        diag.range = compiler::SourceRange{0, doc.text.size()};
        diag.severity = compiler::DiagnosticSeverity::Hint;
        diag.ruleId = "egglog.extract_shared_cte";
        diag.message = "Extract duplicated subquery into a shared CTE";

        compiler::QuickFix qf;
        qf.id = "egglog.extract_shared_cte";
        qf.title = "Extract shared subquery into CTE";
        qf.isPreferred = false;
        qf.edits.push_back(compiler::TextEdit{
            compiler::SourceRange{0, doc.text.size()},
            dagRes.rewrittenWithCteSql});
        diag.quickFixes.push_back(qf);
        appendUniqueQuickFix(bundle.quickFixes, seenFixes, std::move(qf));
        bundle.diagnostics.push_back(std::move(diag));
      }
    } catch (const std::exception &) {
      // DAG CTE extraction must never abort diagnostics.
    } catch (...) {
      // Unexpected non-std exception during DAG CTE extraction.
    }
  }

  try {
    const compiler::DialectProfile profile{doc.dialect, options_.language.extension};
    const auto names = namesForDialect(options_.names, doc.dialect);
    const auto overlay = detail::buildDocumentOverlayCatalog(
        effectiveCatalog_, profile, doc.text, std::string_view::npos);
    detail::augmentDiagnosticsAndHintsV16(profile, doc.text, overlay, names, bundle, seenFixes);
  } catch (const std::exception &) {
    // v16 diagnostics/hints must never abort base LSP diagnostics.
  } catch (...) {
    // Unexpected non-std exception during v16 diagnostics/hints pass.
  }

  return bundle;
}

std::string SqlLspServer::formatDocument(
    std::string_view uri,
    std::optional<compiler::SourceRange> range) const {
  const auto it = documents_.find(std::string(uri));
  if (it == documents_.end()) return {};

  const OpenDocument &doc = it->second;
  compiler::FormatOptions fmtOpts;
  fmtOpts.language = options_.language;
  fmtOpts.bestEffortOnSyntaxError = true;
  const auto effStyle =
      compiler::resolveFormatStyleForUri(doc.dialect, options_.formatStyle, doc.uri);

  if (range.has_value()) {
    const std::size_t len = doc.text.size();
    const std::size_t begin = std::min(range->begin, len);
    const std::size_t end = std::min(std::max(begin, range->end), len);
    const compiler::SourceRange clamped{begin, end};

    if (doc.text.find(';') != std::string::npos) {
      const auto dirtyRes = compiler::formatDirtyStatementsOnly(
          doc.dialect, doc.text, {clamped}, effStyle, fmtOpts);
      if (dirtyRes.ok && dirtyRes.formattedStatementCount > 0) {
        return dirtyRes.sql;
      }
    }

    const auto cstRes = cst::formatStatementRangePreservingTrivia(
        doc.dialect, doc.text, clamped, effStyle, fmtOpts);
    if (cstRes.ok) {
      if (!cstRes.newText.empty()) return cstRes.newText;
      if (!cstRes.edits.empty()) {
        return applyTextEditsDescending(doc.text, cstRes.edits);
      }
      return doc.text;
    }

    const auto formatted = cst::formatSqlRangePreferred(
        doc.dialect, doc.text, clamped, effStyle, fmtOpts);
    return formatted.ok() ? formatted.sql : doc.text;
  }

  const auto formatted = cst::formatSqlPreferred(
      doc.dialect, doc.text, effStyle, fmtOpts);
  return formatted.ok() ? formatted.sql : doc.text;
}

} // namespace quesail::sql::lsp
