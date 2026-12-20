// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect.hpp"
#include "quesail/sql/compiler/source.hpp"
#include <cstddef>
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

struct RewriteRule {
  std::string id;
  std::string title;
  std::string description;
  std::vector<std::string> sourceDialects; // Empty = match all dialects
  std::vector<std::string> targetDialects; // Empty = match all dialects
  int priority = 0;                        // Higher runs first
  bool enabled = true;
  RewriteMatchKind matchKind = RewriteMatchKind::FunctionCall;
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
};

struct RewriteSkippedConflict {
  compiler::SourceRange range;
  std::string ruleId;
  std::string title;
  std::string conflictingRuleId;
  std::string reason;
};

struct RewritePackResult {
  bool ok = true;
  std::string rewrittenSql;
  std::vector<RewriteAppliedEdit> appliedEdits;
  std::vector<RewriteSkippedConflict> skippedConflicts;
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

/**
 * Applies a rewrite rule pack conflict-free, returning the rewritten SQL along
 * with applied edits and any skipped overlapping conflicts.
 */
RewritePackResult applyRewriteRulePack(compiler::Dialect sourceDialect,
                                       compiler::Dialect targetDialect,
                                       std::string_view sql,
                                       const RewriteRulePack &pack);

} // namespace quesail::sql::optimizer
