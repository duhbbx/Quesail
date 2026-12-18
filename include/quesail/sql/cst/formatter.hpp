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

} // namespace quesail::sql::cst
