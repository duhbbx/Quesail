#pragma once
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <string>
#include <string_view>

namespace quesail::sql::cst::fmt_post {

// Scans comment trivia attached to tokens in stmtNode for `quesail-fmt: off` / `on`.
// Returns true if this statement should be emitted verbatim (either entered inside
// an off region, or contains an inline disable directive).
bool updateFormatDirectiveState(const GreenNode &stmtNode,
                                bool &enabledInOut,
                                bool &sawDirectiveInStmt);

// Applies post-layout formatting passes (river alignment, alias alignment,
// assignment alignment, DDL column alignment, trailing comment alignment,
// and maxEmptyLines clamping). All passes are quote- and comment-aware and
// preserve every lexical token and comment verbatim.
std::string applyPostLayoutTransforms(std::string formatted,
                                      const compiler::FormatStyle &style,
                                      std::string_view eol,
                                      bool insideRoutine = false);

// Applies KeywordCase including Capitalize (first ASCII alpha upper, rest lower).
std::string applyKeywordCase(std::string_view text, compiler::KeywordCase kc);

// Verifies sequential preservation of every comment trivia and full non-comment
// lexical token parity between input and formatted output.
bool verifyLosslessOutput(compiler::Dialect dialect,
                          std::string_view input,
                          std::string_view output,
                          const GreenNode &inputRoot,
                          const compiler::FormatOptions &options,
                          std::size_t &commentCountOut,
                          std::string &errorOut);

// Computes exact before/after token source range mapping.
std::vector<compiler::FormatTokenMapping> buildCstTokenMapping(
    compiler::Dialect dialect,
    std::string_view input,
    std::string_view output,
    const compiler::FormatOptions &options);

} // namespace quesail::sql::cst::fmt_post
