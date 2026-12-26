// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/catalog.hpp"
#include "quesail/sql/compiler/language_options.hpp"
#include "quesail/sql/compiler/source.hpp"
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {

inline constexpr std::size_t kRewriteRulePackMaxBytes = 256u * 1024u;
inline constexpr int kRewriteRulePackMaxNestingDepth = 32;
inline constexpr std::size_t kRewriteRuleMaxRegexLength = 512u;

enum class RewriteMatchKind {
  FunctionCall,
  KeywordSequence,
  CstNode,
  Regex,
};

enum class FidelityRiskLevel {
  Exact,
  SemanticDiff,
  Emulated,
  ManualReview,
};

const char *fidelityRiskLevelName(FidelityRiskLevel level) noexcept;

struct RewriteRuleGuard {
  std::optional<std::size_t> minArgs;
  std::optional<std::size_t> maxArgs;
  // Matched against inferred operand TypeFamily names (e.g. "integer", "string", "temporal", "any").
  std::vector<std::string> argTypeFamilies;
  // 0-based operand indices that must be provably Nullability::NotNull.
  std::vector<std::size_t> requireNonNullArgs;
  // Target dialect grammar features (e.g. "qualify", "returning", "cte", "window", "merge").
  std::vector<std::string> requireTargetFeatures;
  // Optional check on whether source dialect treats empty string '' as NULL (Oracle/Dameng).
  std::optional<bool> requireEmptyStringIsNull;

  bool empty() const noexcept {
    return !minArgs.has_value() && !maxArgs.has_value() &&
           argTypeFamilies.empty() && requireNonNullArgs.empty() &&
           requireTargetFeatures.empty() && !requireEmptyStringIsNull.has_value();
  }
};

struct RewriteRule {
  std::string id;
  std::string title;
  std::string description;
  std::vector<std::string> sourceDialects; // Empty = match all dialects
  std::vector<std::string> targetDialects; // Empty = match all dialects
  int priority = 0;                        // Higher runs first
  bool enabled = true;
  RewriteMatchKind matchKind = RewriteMatchKind::FunctionCall;
  FidelityRiskLevel fidelity = FidelityRiskLevel::Exact;
  RewriteRuleGuard where;
  std::string pattern;     // Function name, keyword sequence, CST node kind, or regex
  std::string replacement; // Supports $0, $1..$9, ${args}, $$
  std::string note;
};

struct RewriteRulePack {
  std::string name;
  std::string version;
  std::string description;
  std::vector<RewriteRule> rules;
};

struct RewriteAppliedEdit {
  compiler::TextEdit edit;
  std::string ruleId;
  std::string title;
  int priority = 0;
  std::string note;
  FidelityRiskLevel fidelity = FidelityRiskLevel::Exact;
};

struct RewriteSkippedConflict {
  compiler::SourceRange range;
  std::string ruleId;
  std::string title;
  std::string conflictingRuleId;
  std::string reason;
};

struct RewriteSkippedGuard {
  compiler::SourceRange range;
  std::string ruleId;
  std::string title;
  std::string reason;
};

struct RewritePackResult {
  bool ok = true;
  std::string rewrittenSql;
  std::vector<RewriteAppliedEdit> appliedEdits;
  std::vector<RewriteSkippedConflict> skippedConflicts;
  std::vector<RewriteSkippedGuard> skippedGuards;
  std::vector<compiler::Diagnostic> diagnostics;
};

/**
 * Strictly parses a declarative rewrite rule pack JSON document
 * (max 256 KB, max nesting depth 32). Validates regex rules eagerly.
 */
bool parseRewriteRulePackJson(std::string_view json,
                              RewriteRulePack &out,
                              std::string *errorOut = nullptr);

/**
 * Computes a dry-run preview of all non-overlapping, highest-priority-first
 * rewrite edits applicable from sourceDialect to targetDialect.
 * Never rewrites inside SQL string literals or comments when matching
 * FunctionCall, KeywordSequence, or CstNode rules.
 */
RewritePackResult previewRewriteRulePack(compiler::Dialect sourceDialect,
                                         compiler::Dialect targetDialect,
                                         std::string_view sql,
                                         const RewriteRulePack &pack);

RewritePackResult previewRewriteRulePackWithContext(
    compiler::Dialect sourceDialect,
    compiler::Dialect targetDialect,
    std::string_view sql,
    const RewriteRulePack &pack,
    const compiler::CatalogSnapshot *catalog = nullptr,
    const compiler::LanguageOptions &options = {});

/**
 * Applies a rewrite rule pack conflict-free, returning the rewritten SQL along
 * with applied edits and any skipped overlapping conflicts.
 */
RewritePackResult applyRewriteRulePack(compiler::Dialect sourceDialect,
                                       compiler::Dialect targetDialect,
                                       std::string_view sql,
                                       const RewriteRulePack &pack);

RewritePackResult applyRewriteRulePackWithContext(
    compiler::Dialect sourceDialect,
    compiler::Dialect targetDialect,
    std::string_view sql,
    const RewriteRulePack &pack,
    const compiler::CatalogSnapshot *catalog = nullptr,
    const compiler::LanguageOptions &options = {});

/**
 * Built-in declarative cross-dialect migration rule pack demonstrating typed
 * guards and fidelity risk classifications.
 */
RewriteRulePack builtinMigrationRewritePack();

} // namespace quesail::sql::optimizer
