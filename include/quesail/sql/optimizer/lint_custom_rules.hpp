// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/compilation.hpp"
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {

enum class LintSeverity;
struct LintOptions;

enum class CustomLintMatchKind {
  CstNode,
  BannedFunction,
  BannedKeyword,
  NamingConvention,
  RequireTableComment,
};

enum class CustomFixPosition {
  Replace,
  Before,
  After,
  AppendStatement,
};

struct CustomLintQuickFixTemplate {
  std::string id;
  std::string title;
  std::string replacement;
  CustomFixPosition position = CustomFixPosition::Replace;
  bool isPreferred = true;
};

struct CustomLintRule {
  std::string id;
  std::string code;
  std::string title;
  std::string description;
  std::string message;
  int severity = 3; // Stored as static_cast<int>(LintSeverity), default Warning (3)
  bool enabled = true;
  std::vector<std::string> dialects; // Empty = all dialects
  CustomLintMatchKind matchKind = CustomLintMatchKind::CstNode;

  // CstNode matcher options
  std::vector<std::string> nodeKinds;
  std::string textContains;
  std::string textRegex;
  std::size_t minChildren = 0;
  std::size_t maxDepth = 0; // 0 = unlimited

  // BannedFunction matcher options
  std::vector<std::string> functions;

  // BannedKeyword matcher options (supports single word or space-separated sequence)
  std::vector<std::string> keywords;

  // NamingConvention matcher options
  std::string target; // table|view|index|column|procedure|function|trigger|any
  std::string requiredPrefix;
  std::vector<std::string> forbiddenPrefixes;
  std::string regex;
  std::string caseStyle; // ""|snake_case|lower|upper|camel_case
  std::size_t maxLength = 0;

  // RequireTableComment matcher options
  bool requireColumnComments = false;

  // Optional quick-fix template
  std::optional<CustomLintQuickFixTemplate> quickFix;
};

std::optional<LintOptions> parseLintRulePack(std::string_view text,
                                             std::string *errorOut = nullptr);

std::vector<compiler::Diagnostic> evaluateCustomLintRules(
    compiler::Dialect dialect,
    const std::string &source,
    const compiler::Compilation &compilation,
    const LintOptions &options);

} // namespace quesail::sql::optimizer
