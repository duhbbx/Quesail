// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::cst {

struct SqlLexicalSegment {
  std::size_t begin = 0;
  std::size_t end = 0;
  bool hasMalformedLex = false;
};

/**
 * Splits SQL source into byte-range segments separating healthy regions from
 * line-bounded malformed lexical constructs (unclosed quotes/comments), so a
 * single broken line never poisons diagnostics or formatting for later statements.
 */
std::vector<SqlLexicalSegment> splitSqlAroundMalformedLexLines(std::string_view source);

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

/**
 * Snaps `selection` to the minimal enclosing CST statement or clause node(s)
 * via RedNode (never cutting inside a token or expression), formats only the
 * snapped span, and preserves bytes before and after verbatim (including
 * leading/trailing comments and base indentation).
 * Returns `sql` unchanged for empty, out-of-bounds, or unformattable selections.
 */
std::string formatSqlRange(
    compiler::Dialect dialect,
    std::string_view sql,
    compiler::SourceRange selection,
    const compiler::FormatOptions &options = {});

} // namespace quesail::sql::cst
