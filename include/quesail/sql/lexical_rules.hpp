// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect.hpp"
#include <cstddef>
#include <string_view>

namespace quesail::sql::lexical {

struct DialectLexicalFlags {
  bool nestedComments = false;
  bool hashLineComment = false;
  bool slashSlashComment = false;
  bool mySqlDashComment = false;
  bool crEndsLineComment = false;
  bool dollarQuoting = false;
  bool doubleDollarOnly = false;
  bool unicodeEscapeIdent = false;
  bool pgBitHexLiteral = false;
  bool backtickIdent = false;
  bool bracketIdent = false;
  bool accessDateLiteral = false;
  bool doubleQuoteString = false;
  bool backslashEscapesInSingle = false;
  bool backslashEscapesInDouble = false;
  bool pgEscapeString = false;
  bool cockroachByteEscape = false;
  bool doubleBracketEscape = false;
  bool alternativeQuote = false;
  bool alternativeQuoteOracle = false;
};

DialectLexicalFlags flagsForProfile(compiler::DialectProfile profile);

struct ScanResult {
  bool matched = false;
  bool closed = true;
  bool isString = false;
  std::size_t end = 0;
};

// Returns end offset (> pos) when a single-line comment starts at pos; otherwise returns pos.
std::size_t scanLineComment(std::string_view s, std::size_t pos, const DialectLexicalFlags &flags);

// Scans a block comment starting with `/*` at pos (supporting nested comments when enabled).
ScanResult scanBlockComment(std::string_view s, std::size_t pos, bool nestedComments);

// Scans PostgreSQL-style dollar-quoted strings ($tag$...$tag$ or $$...$$).
ScanResult scanDollarQuote(std::string_view s, std::size_t pos, bool doubleDollarOnly);

// Scans standard/dialect quoted string, identifier, bit/hex/unicode/escape-prefixed literal, or bracket identifier.
ScanResult scanQuotedToken(std::string_view s, std::size_t pos, const DialectLexicalFlags &flags,
                           bool bracketIdentOverride = false);

// Scans multi-character punctuation/operators starting at pos (always returns >= pos + 1 when pos < s.size()).
std::size_t scanMultiCharOperator(std::string_view s, std::size_t pos, compiler::DialectProfile profile);

} // namespace quesail::sql::lexical
