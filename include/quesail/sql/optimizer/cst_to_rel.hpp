// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {

struct CstToRelResult {
  LogicalPlan plan;
  bool loweredFromCst = false;
  std::vector<std::string> scanTables;
  std::vector<std::string> diagnostics;
};

// Lowers a SELECT statement directly from an existing lossless Green CST
// into RelNode + RexArena without constructing ASTContext or ModelProgram.
CstToRelResult lowerCstToRel(const cst::GreenNode &root,
                             std::string_view source,
                             compiler::Dialect dialect,
                             const compiler::CatalogSnapshot *catalog = nullptr);

// Convenience overload: parses via cst::parseSqlCst and lowers directly.
CstToRelResult lowerCstToRel(compiler::Dialect dialect,
                             std::string_view source,
                             const compiler::CatalogSnapshot *catalog = nullptr,
                             compiler::LanguageOptions options = {});

} // namespace quesail::sql::optimizer
