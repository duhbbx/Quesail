// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

struct CstModelLoweringResult {
  ModelProgram program;
  std::vector<QueryId> bindingOrder;
  std::vector<Diagnostic> diagnostics;
  bool supported = false;
};

// Lowers a Green CST directly into ModelProgram without touching ASTContext.
CstModelLoweringResult lowerCstToModel(
    const cst::GreenNode &root,
    std::string_view source,
    Dialect dialect,
    const CatalogSnapshot *catalog = nullptr,
    NameResolutionContext names = {},
    LanguageOptions options = {});

// Pure CST-only path: parses via parseSqlCst(..., preferMainParserEvents=false)
// so legacy Parser/ASTContext never run, then lowers into ModelProgram.
CstModelLoweringResult lowerSqlCstToModel(
    Dialect dialect,
    std::string_view source,
    const CatalogSnapshot *catalog = nullptr,
    NameResolutionContext names = {},
    LanguageOptions options = {});

// End-to-end ASTContext-free compilation for supported statements:
// CST -> ModelProgram -> inferSqlTypes -> validateModelSemantics.
// Compilation::statements stays empty and Compilation::ast stays untouched.
std::unique_ptr<Compilation> compileCstDirectToAnalyzedModel(
    Dialect dialect,
    std::string source,
    LanguageOptions options = {},
    const CatalogSnapshot *catalog = nullptr,
    NameResolutionContext names = {});

// Reuses an already-parsed lossless Green CST without re-lexing or re-parsing.
std::unique_ptr<Compilation> compileCstDirectFromGreen(
    Dialect dialect,
    std::string source,
    const cst::GreenNode &green,
    LanguageOptions options = {},
    const CatalogSnapshot *catalog = nullptr,
    NameResolutionContext names = {});

} // namespace quesail::sql::compiler
