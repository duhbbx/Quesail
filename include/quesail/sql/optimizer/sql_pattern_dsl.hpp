// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_kind.hpp"
#include "quesail/sql/compiler/source.hpp"
#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {

struct SqlPatternRule {
  std::string id;
  std::string title;
  std::string message;
  std::string pattern;
  std::string rewrite;
  compiler::DiagnosticSeverity severity = compiler::DiagnosticSeverity::Warning;
  std::map<std::string, std::string> metavarRegexConstraints;
  std::vector<compiler::Dialect> dialects;
};

struct SqlPatternMatch {
  std::string ruleId;
  compiler::SourceRange range;
  std::map<std::string, std::string> captures;
  std::string replacement;
};

std::vector<SqlPatternMatch> matchSqlPattern(
    compiler::DialectProfile profile,
    std::string_view sql,
    const SqlPatternRule &rule);

std::vector<compiler::Diagnostic> lintWithPatternRules(
    compiler::DialectProfile profile,
    std::string_view sql,
    const std::vector<SqlPatternRule> &rules);

std::string applyPatternRewrites(
    compiler::DialectProfile profile,
    std::string_view sql,
    const std::vector<SqlPatternRule> &rules,
    std::size_t *appliedCountOut = nullptr);

std::vector<SqlPatternRule> parseSqlPatternRulePack(
    std::string_view dslText,
    std::string *errorOut = nullptr);

} // namespace quesail::sql::optimizer
