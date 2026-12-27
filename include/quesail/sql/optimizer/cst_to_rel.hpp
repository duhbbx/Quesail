// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {

struct CstRelProvenance {
  RelId relId = 0;
  RelKind relKind = RelKind::Values;
  cst::SyntaxKind cstKind = cst::SyntaxKind::Statement;
  compiler::SourceRange range{};
};

struct CstToRelResult {
  LogicalPlan plan;
  bool loweredFromCst = false;
  std::vector<std::string> scanTables;
  std::vector<std::string> diagnostics;
  compiler::StatementKind statementKind = compiler::StatementKind::Select;
  std::vector<std::string> cteNames;
  bool hasRecursiveCte = false;
  bool hasWindow = false;
  bool hasSetOperation = false;
  std::vector<CstRelProvenance> provenance;
};

// Lowers a SELECT, WITH / WITH RECURSIVE, set-operation, window, or DML
// (INSERT / UPDATE / DELETE) statement from a lossless Green CST into
// RelNode + RexArena while preserving byte-range provenance back to CST nodes.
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
