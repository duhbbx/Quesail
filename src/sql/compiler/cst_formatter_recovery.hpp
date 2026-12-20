#pragma once
#include "quesail/sql/compiler/formatter.hpp"
#include <string>
#include <string_view>

namespace quesail::sql::cst::cst_recovery {

struct BestEffortResult {
  bool ok = false;
  std::string sql;
  bool hadLexError = false;
};

// Fast single-pass check for unclosed '...', "...", `...`, $tag$...$tag$, or /*...*/.
bool hasUnterminatedLexicalConstruct(std::string_view text);

// Verifies that removing ASCII whitespace leaves identical non-whitespace sequences
// (case-insensitive only for unquoted ASCII word bytes; byte-exact for strings,
// quoted identifiers, comments, templates, symbols, and unterminated tails).
bool verifyBestEffortLossless(std::string_view input, std::string_view output);

// Zero-fail, quote/comment/template-aware best-effort SQL formatter for malformed,
// incomplete, unbalanced, or unterminated SQL statements.
BestEffortResult formatBestEffortResilient(compiler::Dialect dialect,
                                           std::string_view source,
                                           const compiler::FormatStyle &style,
                                           const compiler::FormatOptions &options,
                                           std::string_view eol);

} // namespace quesail::sql::cst::cst_recovery
