// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/lsp/server.hpp"
#include "quesail/sql/compiler/formatter_v16.hpp"
#include "quesail/sql/compiler/ide_v16_intellisense.hpp"
#include "quesail/sql/compiler/lexer_bridge.hpp"
#include "quesail/sql/compiler/overlay_catalog.hpp"
#include "quesail/sql/compiler/procedural_deep_lowering.hpp"
#include "quesail/sql/compiler/procedural_rvsdg.hpp"
#include "quesail/sql/compiler/procedural_taint_ai.hpp"
#include "quesail/sql/compiler/semistructured_fd_analysis.hpp"
#include "quesail/sql/optimizer/counterexample_generator.hpp"
#include "quesail/sql/optimizer/deep_semantic_lint.hpp"
#include "quesail/sql/optimizer/dialect_cost_extractor.hpp"
#include "quesail/sql/optimizer/differential_test_synth.hpp"
#include "quesail/sql/optimizer/migration_safety_prover.hpp"
#include "quesail/sql/optimizer/semantic_query_opt.hpp"
#include "quesail/sql/optimizer/sql_pattern_dsl.hpp"
#include "quesail/sql/optimizer/workload_index_advisor.hpp"
#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace quesail::sql::lsp {
namespace {

std::string upperAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char ch : s) out.push_back(static_cast<char>(std::toupper(ch)));
  return out;
}

bool textMayContainDdlV16(std::string_view s) {
  const std::string up = upperAscii(s);
  return up.find("CREATE") != std::string::npos ||
         up.find("ALTER") != std::string::npos ||
         up.find("DROP") != std::string::npos;
}

bool textMayBeProcedural(std::string_view s) {
  const std::string up = upperAscii(s);
  return up.find("CREATE PROCEDURE") != std::string::npos ||
         up.find("CREATE OR REPLACE PROCEDURE") != std::string::npos ||
         up.find("CREATE FUNCTION") != std::string::npos ||
         up.find("CREATE OR REPLACE FUNCTION") != std::string::npos ||
         up.find("EXECUTE IMMEDIATE") != std::string::npos ||
         (up.find("DECLARE") != std::string::npos && up.find("BEGIN") != std::string::npos);
}

bool endsWithJoinKeyword(std::string_view prefix) {
  std::size_t end = prefix.size();
  while (end > 0 && std::isspace(static_cast<unsigned char>(prefix[end - 1])) != 0) {
    --end;
  }
  if (end < 4) return false;
  std::size_t begin = end;
  while (begin > 0 && (std::isalpha(static_cast<unsigned char>(prefix[begin - 1])) != 0 ||
                       prefix[begin - 1] == '_')) {
    --begin;
  }
  return upperAscii(prefix.substr(begin, end - begin)) == "JOIN";
}

std::string fixDedupKey(const compiler::QuickFix &qf) {
  std::string key = qf.id + "|" + qf.title;
  for (const auto &ed : qf.edits) {
    key += "|" + std::to_string(ed.range.begin) + ":" + std::to_string(ed.range.end) + "=" + ed.replacement;
  }
  return key;
}

void pushUniqueFix(std::vector<compiler::QuickFix> &out,
                   std::unordered_set<std::string> &seen,
                   compiler::QuickFix qf) {
  if (qf.edits.empty() && qf.title.empty()) return;
  if (seen.insert(fixDedupKey(qf)).second) {
    out.push_back(std::move(qf));
  }
}

compiler::NameResolutionContext namesForProfile(const compiler::NameResolutionContext &base,
                                                compiler::Dialect dialect) {
  compiler::NameResolutionContext copy = base;
  copy.dialect = dialect;
  return copy;
}

} // namespace

namespace detail {

compiler::OverlayCatalog buildDocumentOverlayCatalog(
    const compiler::CatalogSnapshot &base,
    compiler::DialectProfile profile,
    std::string_view docText,
    std::size_t upToByteOffset) {
  compiler::OverlayCatalog overlay(&base, profile);
  if (textMayContainDdlV16(docText)) {
    (void)overlay.applyScript(docText, upToByteOffset);
  }
  return overlay;
}

void augmentCompletionsV16(
    compiler::DialectProfile profile,
    std::string_view docText,
    std::size_t byteOffset,
    const compiler::CatalogSnapshot &overlayCat,
    const compiler::NameResolutionContext &names,
    compiler::CompletionResult &result) {
  // 1. Postfix semantic templates (e.g. orders.sel, col.nn, amt.coalesce).
  const auto postfix = compiler::expandPostfixTemplate(profile, docText, byteOffset);
  if (postfix.matched) {
    compiler::CompletionItem item;
    item.label = "." + postfix.templateName;
    item.insertText = postfix.edit.replacement;
    item.replacement = postfix.edit.range;
    item.detail = "Postfix template";
    item.kind = compiler::CompletionKind::Snippet;
    item.priority = 1000;
    item.cursor = item.insertText.size();
    result.items.insert(result.items.begin(), std::move(item));
  }

  // 2. Implicit FK graph multi-hop JOIN completion after JOIN keyword.
  const std::string_view before = docText.substr(0, std::min(byteOffset, docText.size()));
  if (endsWithJoinKeyword(before)) {
    const auto suggestions = compiler::suggestFkGraphJoins(profile, before, overlayCat, names, 3);
    std::unordered_set<std::string> seenLabels;
    for (const auto &it : result.items) seenLabels.insert(it.label);
    for (const auto &sug : suggestions) {
      const std::string lbl = "FK JOIN " + sug.targetTable;
      if (!seenLabels.insert(lbl).second) continue;
      std::string snippet = sug.joinClauseSql;
      if (snippet.compare(0, 5, "JOIN ") == 0) {
        snippet = snippet.substr(5);
      }
      compiler::CompletionItem item;
      item.label = lbl;
      item.insertText = std::move(snippet);
      item.replacement = compiler::SourceRange{byteOffset, byteOffset};
      item.detail = std::to_string(sug.hopCount) + "-hop FK join";
      item.kind = compiler::CompletionKind::Snippet;
      item.priority = 900 - static_cast<int>(sug.hopCount * 10);
      item.cursor = item.insertText.size();
      result.items.push_back(std::move(item));
    }
  }
}

void augmentDiagnosticsAndHintsV16(
    compiler::DialectProfile profile,
    std::string_view docText,
    const compiler::CatalogSnapshot &overlayCat,
    const compiler::NameResolutionContext &names,
    LspDiagnosticsBundle &bundle,
    std::unordered_set<std::string> &seenFixes) {
  // 1. Deep semantic lint with concrete Quick Fixes.
  try {
    const auto deepDiags = optimizer::runDeepSemanticLint(profile, docText, &overlayCat, names);
    for (auto d : deepDiags) {
      for (const auto &qf : d.quickFixes) {
        pushUniqueFix(bundle.quickFixes, seenFixes, qf);
      }
      bundle.diagnostics.push_back(std::move(d));
    }
  } catch (const std::exception &) {
    // Optional v16 refinement pass failed; base diagnostics remain intact.
  } catch (...) {
    // Unexpected non-std exception in optional v16 refinement pass.
  }

  // 2. Semi-structured JSON/STRUCT/VARIANT path issues.
  try {
    const auto ss = compiler::analyzeSemiStructuredPaths(profile, docText, &overlayCat);
    for (const auto &issue : ss.issues) {
      compiler::Diagnostic d;
      d.code = compiler::DiagnosticCode::InvalidQueryShape;
      d.severity = issue.isError ? compiler::DiagnosticSeverity::Error
                                 : compiler::DiagnosticSeverity::Warning;
      d.ruleId = issue.code;
      d.message = issue.message;
      const std::size_t hit = issue.path.empty() ? std::string_view::npos : docText.find(issue.path);
      d.range = (hit != std::string_view::npos)
                    ? compiler::SourceRange{hit, hit + issue.path.size()}
                    : compiler::SourceRange{0, std::min<std::size_t>(docText.size(), 1)};
      bundle.diagnostics.push_back(std::move(d));
    }
  } catch (const std::exception &) {
    // Optional v16 refinement pass failed; base diagnostics remain intact.
  } catch (...) {
    // Unexpected non-std exception in optional v16 refinement pass.
  }

  // 3. RVSDG procedural abstract interpretation & SQL injection taint analysis.
  if (textMayBeProcedural(docText)) {
    try {
      const auto graph = compiler::buildProceduralRvsdg(profile, docText);
      const auto ai = compiler::analyzeProceduralRvsdg(graph);
      for (const auto &f : ai.findings) {
        compiler::Diagnostic d;
        d.code = f.isSecurityCritical ? compiler::DiagnosticCode::DynamicSqlRuntime
                                      : compiler::DiagnosticCode::InvalidQueryShape;
        d.severity = f.isSecurityCritical ? compiler::DiagnosticSeverity::Error
                                          : compiler::DiagnosticSeverity::Warning;
        d.ruleId = f.code;
        d.message = f.message;
        d.range = compiler::SourceRange{0, std::min<std::size_t>(docText.size(), 1)};
        bundle.diagnostics.push_back(std::move(d));
      }
    } catch (const std::exception &) {
      // Optional v16 RVSDG/taint pass failed; base diagnostics remain intact.
    } catch (...) {
      // Unexpected non-std exception in optional v16 RVSDG/taint pass.
    }
  }

  // 4. Semantic Inlay Hints (INSERT positional column names & implicit casts).
  try {
    std::unordered_set<std::size_t> existingOffsets;
    for (const auto &h : bundle.inlayHints) existingOffsets.insert(h.offset);
    const auto semHints = compiler::computeSemanticInlayHints(profile, docText, overlayCat, names);
    for (const auto &sh : semHints) {
      if (!existingOffsets.insert(sh.byteOffset).second) continue;
      compiler::SqlInlayHint out;
      out.offset = sh.byteOffset;
      out.kind = (sh.kind == compiler::SemanticInlayHintKind::InsertColumnName)
                     ? compiler::SqlInlayHintKind::InsertColumn
                     : compiler::SqlInlayHintKind::ParameterName;
      out.label = sh.label;
      bundle.inlayHints.push_back(std::move(out));
    }
  } catch (const std::exception &) {
    // Optional v16 refinement pass failed; base diagnostics remain intact.
  } catch (...) {
    // Unexpected non-std exception in optional v16 refinement pass.
  }
}

void augmentOpenDocDiagnosticsV16(
    const compiler::CatalogSnapshot &baseCatalog,
    compiler::DialectProfile profile,
    std::string_view docText,
    const compiler::NameResolutionContext &baseNames,
    std::vector<compiler::Diagnostic> &diags,
    std::vector<compiler::SqlInlayHint> &hints) {
  const auto overlay = buildDocumentOverlayCatalog(baseCatalog, profile, docText, std::string_view::npos);
  LspDiagnosticsBundle bundle;
  bundle.diagnostics = std::move(diags);
  bundle.inlayHints = std::move(hints);
  std::unordered_set<std::string> seenFixes;
  augmentDiagnosticsAndHintsV16(profile, docText, overlay, namesForProfile(baseNames, profile.dialect), bundle, seenFixes);
  diags = std::move(bundle.diagnostics);
  hints = std::move(bundle.inlayHints);
}

} // namespace detail

std::string SqlLspServer::formatDirtyRanges(
    std::string_view uri,
    const std::vector<compiler::SourceRange> &dirtyRanges) const {
  const auto it = documents_.find(std::string(uri));
  if (it == documents_.end()) return {};
  const OpenDocument &doc = it->second;
  compiler::FormatOptions fmtOpts;
  fmtOpts.language = options_.language;
  fmtOpts.bestEffortOnSyntaxError = true;
  const auto effStyle =
      compiler::resolveFormatStyleForUri(doc.dialect, options_.formatStyle, doc.uri);
  const auto res = compiler::formatDirtyStatementsOnly(
      doc.dialect, doc.text, dirtyRanges, effStyle, fmtOpts);
  return res.ok ? res.sql : doc.text;
}

compiler::AiValidationReport SqlLspServer::validateAiSql(
    std::string_view uri,
    std::string_view candidateSql) const {
  const auto it = documents_.find(std::string(uri));
  const compiler::Dialect dialect = (it != documents_.end()) ? it->second.dialect : options_.defaultDialect;
  const compiler::DialectProfile profile{dialect, options_.language.extension};
  const auto names = namesForProfile(options_.names, dialect);
  if (it != documents_.end()) {
    const auto overlay = detail::buildDocumentOverlayCatalog(
        effectiveCatalog_, profile, it->second.text, std::string_view::npos);
    return compiler::validateAiSqlCandidate(profile, candidateSql, overlay, names);
  }
  return compiler::validateAiSqlCandidate(profile, candidateSql, effectiveCatalog_, names);
}

optimizer::ExtendedEquivalenceReport SqlLspServer::checkEquivalenceWithWitness(
    std::string_view uri,
    std::string_view lhsSql,
    std::string_view rhsSql) const {
  const auto it = documents_.find(std::string(uri));
  const compiler::Dialect dialect = (it != documents_.end()) ? it->second.dialect : options_.defaultDialect;
  const compiler::DialectProfile profile{dialect, options_.language.extension};
  const auto names = namesForProfile(options_.names, dialect);
  if (it != documents_.end()) {
    const auto overlay = detail::buildDocumentOverlayCatalog(
        effectiveCatalog_, profile, it->second.text, std::string_view::npos);
    return optimizer::checkEquivalenceWithCounterexample(profile, lhsSql, rhsSql, overlay, names);
  }
  return optimizer::checkEquivalenceWithCounterexample(profile, lhsSql, rhsSql, effectiveCatalog_, names);
}

compiler::StyleInferenceReport SqlLspServer::inferFormatStyle(
    compiler::Dialect dialect,
    const std::vector<std::string_view> &samples) const {
  return compiler::inferFormatStyleFromCorpus(
      compiler::DialectProfile{dialect, options_.language.extension}, samples);
}

std::vector<compiler::Diagnostic> SqlLspServer::lintWithPatternDsl(
    std::string_view uri,
    std::string_view dslText) const {
  const auto it = documents_.find(std::string(uri));
  if (it == documents_.end()) return {};
  const OpenDocument &doc = it->second;
  std::string err;
  const auto rules = optimizer::parseSqlPatternRulePack(dslText, &err);
  if (rules.empty()) return {};
  return optimizer::lintWithPatternRules(
      compiler::DialectProfile{doc.dialect, options_.language.extension}, doc.text, rules);
}

optimizer::ConsolidatedIndexPlan SqlLspServer::solveWorkloadIndexes(
    std::string_view uri,
    const std::vector<optimizer::WorkloadQuery> &workload,
    const optimizer::WorkloadIndexSolverOptions &options) const {
  const auto it = documents_.find(std::string(uri));
  const compiler::Dialect dialect = (it != documents_.end()) ? it->second.dialect : options_.defaultDialect;
  const compiler::DialectProfile profile{dialect, options_.language.extension};
  if (it != documents_.end()) {
    const auto overlay = detail::buildDocumentOverlayCatalog(
        effectiveCatalog_, profile, it->second.text, std::string_view::npos);
    return optimizer::solveWorkloadIndexPlan(profile, overlay, workload, options);
  }
  return optimizer::solveWorkloadIndexPlan(profile, effectiveCatalog_, workload, options);
}

optimizer::SemanticOptReport SqlLspServer::optimizeSemantically(
    std::string_view uri,
    std::string_view sql,
    const optimizer::SemanticOptConfig &config) const {
  const auto it = documents_.find(std::string(uri));
  const compiler::Dialect dialect = (it != documents_.end()) ? it->second.dialect : options_.defaultDialect;
  const compiler::DialectProfile profile{dialect, options_.language.extension};
  const auto names = namesForProfile(options_.names, dialect);
  if (it != documents_.end()) {
    const auto overlay = detail::buildDocumentOverlayCatalog(
        effectiveCatalog_, profile, it->second.text, std::string_view::npos);
    return optimizer::runSemanticQueryOptimization(profile, sql, overlay, names, config);
  }
  return optimizer::runSemanticQueryOptimization(profile, sql, effectiveCatalog_, names, config);
}

optimizer::MultiDialectExtractionReport SqlLspServer::extractMultiDialectSql(
    std::string_view uri,
    std::string_view sql,
    const std::vector<compiler::DialectProfile> &targets) const {
  const auto it = documents_.find(std::string(uri));
  const compiler::Dialect dialect = (it != documents_.end()) ? it->second.dialect : options_.defaultDialect;
  const compiler::DialectProfile profile{dialect, options_.language.extension};
  const auto names = namesForProfile(options_.names, dialect);
  if (it != documents_.end()) {
    const auto overlay = detail::buildDocumentOverlayCatalog(
        effectiveCatalog_, profile, it->second.text, std::string_view::npos);
    return optimizer::extractBestSqlAcrossDialects(profile, sql, targets, &overlay, names);
  }
  return optimizer::extractBestSqlAcrossDialects(profile, sql, targets, &effectiveCatalog_, names);
}

compiler::ProceduralDeepLoweringResult SqlLspServer::lowerProceduralMigration(
    compiler::DialectProfile source,
    compiler::DialectProfile target,
    std::string_view sql) const {
  return compiler::lowerProceduralDeepSemantics(source, target, sql);
}

optimizer::DifferentialTestSuite SqlLspServer::synthesizeDifferentialTests(
    std::string_view uri,
    compiler::DialectProfile source,
    compiler::DialectProfile target,
    std::string_view sourceSql,
    std::string_view targetSql) const {
  const auto it = documents_.find(std::string(uri));
  if (it != documents_.end()) {
    const auto overlay = detail::buildDocumentOverlayCatalog(
        effectiveCatalog_, source, it->second.text, std::string_view::npos);
    return optimizer::synthesizeDifferentialTestSuite(source, target, sourceSql, targetSql, &overlay);
  }
  return optimizer::synthesizeDifferentialTestSuite(source, target, sourceSql, targetSql, &effectiveCatalog_);
}

optimizer::MigrationSafetyReport SqlLspServer::proveMigrationSafety(
    std::string_view uri,
    compiler::DialectProfile profile,
    std::string_view upMigrationSql,
    const optimizer::MigrationSafetyOptions &options) const {
  const auto it = documents_.find(std::string(uri));
  if (it != documents_.end()) {
    const auto overlay = detail::buildDocumentOverlayCatalog(
        effectiveCatalog_, profile, it->second.text, std::string_view::npos);
    return optimizer::proveMigrationSafety(profile, upMigrationSql, &overlay, options);
  }
  return optimizer::proveMigrationSafety(profile, upMigrationSql, &effectiveCatalog_, options);
}

} // namespace quesail::sql::lsp
