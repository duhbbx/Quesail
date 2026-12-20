#pragma once
#include "quesail/sql/compiler/formatter.hpp"
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::cst::cst_recovery {

struct BestEffortResult {
  bool ok = false;
  std::string sql;
  bool hadLexError = false;
};

struct LexicalSegment {
  std::string_view text;
  bool hasMalformedLex = false;
};

// Splits source into healthy segments and line-bounded malformed lexical segments
// (e.g. unclosed quotes/comments) so a single broken line cannot poison later statements.
std::vector<LexicalSegment> splitAroundMalformedLexLines(std::string_view source);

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
