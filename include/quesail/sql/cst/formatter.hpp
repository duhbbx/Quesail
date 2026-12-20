// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <cstddef>
#include <string>
#include <string_view>

namespace quesail::sql::cst {

struct CstFormatResult {
  bool ok = false;
  std::string sql;
  std::size_t preservedComments = 0;
  std::size_t formattedStatements = 0;
  std::size_t verbatimErrorStatements = 0;
  std::size_t bestEffortFormattedStatements = 0;
  std::string error;
};

/**
 * Full-document lossless CST formatter preserving all leading/trailing/inline
 * comments while applying Wadler-Lindig layout and dialect-aware keyword case.
 * Statements containing CST parse errors are emitted verbatim without corruption.
 */
CstFormatResult formatSqlCstPreservingTrivia(
    compiler::Dialect dialect,
    std::string_view source,
    const compiler::FormatStyle &style = {},
    const compiler::FormatOptions &options = {},
    GreenNodeCache *cache = nullptr);

/**
 * Preferred lossless full-document SQL formatter entrypoint: runs
 * formatSqlCstPreservingTrivia first and falls back to compiler::formatSql
 * only when the CST formatter cannot safely format the document.
 */
compiler::FormatResult formatSqlPreferred(
    compiler::Dialect dialect,
    std::string source,
    const compiler::FormatStyle &style = {},
    compiler::FormatOptions options = {},
    GreenNodeCache *cache = nullptr);

/**
 * Preferred lossless range SQL formatter entrypoint: runs
 * formatStatementRangePreservingTrivia first and falls back to
 * compiler::formatSqlRange when CST range formatting fails.
 */
compiler::FormatResult formatSqlRangePreferred(
    compiler::Dialect dialect,
    std::string source,
    compiler::SourceRange range,
    const compiler::FormatStyle &style = {},
    compiler::FormatOptions options = {},
    GreenNodeCache *cache = nullptr);

} // namespace quesail::sql::cst
