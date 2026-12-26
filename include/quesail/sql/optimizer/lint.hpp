// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/compilation.hpp"
#include "quesail/sql/optimizer/lint_custom_rules.hpp"
#include <cstddef>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace quesail::sql::optimizer {

enum class LintSeverity { Off, Hint, Info, Warning, Error };

enum class LintCategory { Correctness, Performance, Maintainability, Style, Safety };

struct LintRuleDescriptor {
  std::string id;
  std::string code;
  std::string title;
  std::string description;
  LintCategory category = LintCategory::Maintainability;
  LintSeverity defaultSeverity = LintSeverity::Warning;
  bool hasQuickFix = false;
};

class LintRuleRegistry {
public:
  static LintRuleRegistry &instance();

  std::vector<LintRuleDescriptor> allRules() const;
  std::optional<LintRuleDescriptor> findRule(std::string_view idOrCode) const;
  void registerRule(LintRuleDescriptor descriptor);

private:
  LintRuleRegistry();

  mutable std::mutex mutex_;
  std::vector<LintRuleDescriptor> rules_;
};

struct LintOptions {
  bool enabled = true;
  std::unordered_set<std::string> disabledRules;
  std::size_t maxDiagnostics = 64;
  std::unordered_map<std::string, LintSeverity> ruleSeverities;
  bool respectInlineSuppressions = true;
  std::vector<CustomLintRule> customRules;

  static std::optional<LintOptions> parseJsonConfig(std::string_view jsonText,
                                                    std::string *errorOut = nullptr);
  static std::optional<LintOptions> parseConfig(std::string_view configText,
                                                std::string *errorOut = nullptr);
};

std::vector<compiler::Diagnostic> lintSql(compiler::Dialect dialect,
                                          const std::string &source,
                                          const compiler::Compilation &compilation,
                                          const compiler::CatalogSnapshot *catalog = nullptr,
                                          const compiler::NameResolutionContext &names = {},
                                          const LintOptions &options = {});

std::optional<std::string> formatColumnLineage(const compiler::ModelStatement &stmt,
                                               std::size_t projectionIndex,
                                               const compiler::ModelProgram &program);

} // namespace quesail::sql::optimizer
