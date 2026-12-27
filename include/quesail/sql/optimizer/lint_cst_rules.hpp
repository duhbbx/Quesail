// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/quick_fix.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {

// Zero-copy CST-first syntax lint rules operating directly on an immutable
// Green CST without constructing ASTContext or ModelProgram.
std::vector<compiler::Diagnostic> lintSqlCst(const cst::GreenNode &root,
                                             std::string_view source,
                                             const LintOptions &options = {});

// Convenience overload: parses via cst::parseSqlCst and runs CST lint rules.
std::vector<compiler::Diagnostic> lintSqlCst(compiler::Dialect dialect,
                                             std::string_view source,
                                             const LintOptions &options = {},
                                             compiler::LanguageOptions langOptions = {});

// Surgical byte-range quick-fixes derived purely from the lossless Green CST
// (works even when full AST compilation fails).
std::vector<compiler::QuickFix> computeCstLintQuickFixes(const cst::GreenNode &root,
                                                         std::string_view source,
                                                         const LintOptions &options = {});

} // namespace quesail::sql::optimizer
