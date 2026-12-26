// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_kind.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace quesail::sql::lexical {

enum AsciiCharClass : std::uint8_t {
  kCharNone      = 0,
  kCharSpace     = 1u << 0,
  kCharLineBreak = 1u << 1,
  kCharDigit     = 1u << 2,
  kCharAlpha     = 1u << 3,
  kCharWordStart = 1u << 4,
  kCharWordPart  = 1u << 5,
  kCharHex       = 1u << 6,
  kCharQuote     = 1u << 7
};

constexpr std::array<std::uint8_t, 256> buildAsciiCharClassTable() noexcept {
  std::array<std::uint8_t, 256> lut{};
  for (int c = 0; c < 256; ++c) {
    std::uint8_t m = kCharNone;
    if (c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r') {
      m = static_cast<std::uint8_t>(m | kCharSpace);
    }
    if (c == '\n' || c == '\r') {
      m = static_cast<std::uint8_t>(m | kCharLineBreak);
    }
    if (c >= '0' && c <= '9') {
      m = static_cast<std::uint8_t>(m | kCharDigit | kCharWordPart | kCharHex);
    }
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
      m = static_cast<std::uint8_t>(m | kCharAlpha | kCharWordStart | kCharWordPart);
    }
    if ((c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) {
      m = static_cast<std::uint8_t>(m | kCharHex);
    }
    if (c == '_' || c >= 128) {
      m = static_cast<std::uint8_t>(m | kCharWordStart | kCharWordPart);
    }
    if (c == '$') {
      m = static_cast<std::uint8_t>(m | kCharWordPart);
    }
    if (c == '\'' || c == '"' || c == '`') {
      m = static_cast<std::uint8_t>(m | kCharQuote);
    }
    lut[static_cast<std::size_t>(c)] = m;
  }
  return lut;
}

inline constexpr std::array<std::uint8_t, 256> kAsciiCharClass = buildAsciiCharClassTable();

constexpr bool isAsciiSpaceFast(unsigned char c) noexcept {
  return (kAsciiCharClass[c] & kCharSpace) != 0u;
}
constexpr bool isDigitFast(unsigned char c) noexcept {
  return (kAsciiCharClass[c] & kCharDigit) != 0u;
}
constexpr bool isWordStartFast(unsigned char c) noexcept {
  return (kAsciiCharClass[c] & kCharWordStart) != 0u;
}
constexpr bool isWordPartFast(unsigned char c) noexcept {
  return (kAsciiCharClass[c] & kCharWordPart) != 0u;
}
constexpr bool isHexFast(unsigned char c) noexcept {
  return (kAsciiCharClass[c] & kCharHex) != 0u;
}
constexpr unsigned char toAsciiUpperFast(unsigned char c) noexcept {
  return (c >= 'a' && c <= 'z') ? static_cast<unsigned char>(c - ('a' - 'A')) : c;
}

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
  bool tracksH2ModeDirective = false;
  bool usesGoogleQuotedToken = false;
  bool usesImpalaQuotedToken = false;
  bool usesWarehouseQuotedToken = false;
  bool sqlServerAtWord = false;
  bool sqlServerHashWord = false;
  bool oracleHashInWord = false;
  bool intersystemsPercentWord = false;
  bool nationalStringPrefix = false;
  bool isMySqlFamilyLexical = false;
  bool isMySqlExactLexical = false;
  bool isPostgresFamilyLexical = false;
  bool isOracleFamilyLexical = false;
  bool isOracleOrMariaDbPackage = false;
  bool isFirebirdLexical = false;
  bool isMonetDbLexical = false;
};

DialectLexicalFlags flagsForProfile(compiler::DialectProfile profile);
compiler::DialectProfile oracleReferenceProfile() noexcept;
bool isCompoundScriptPrefix(const std::vector<std::string> &words,
                            compiler::DialectProfile profile);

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

struct FastStatementSpan {
  std::size_t begin = 0;    // byte offset of first non-whitespace/comment token
  std::size_t end = 0;      // byte offset after statement (excluding trailing delimiter)
  std::size_t rawBegin = 0; // byte offset starting from previous statement boundary
  std::size_t rawEnd = 0;   // byte offset including trailing delimiter if terminated
  bool terminated = false;
};

// Returns true for standard semicolon-delimited dialects eligible for the
// zero-token-allocation fast script boundary scanner (when no cursor is needed).
bool supportsFastSimpleScriptSplit(compiler::DialectProfile profile) noexcept;

/**
 * Zero-token-allocation script boundary scanner for non-procedural SQL scripts.
 * Uses a portable 8-byte SWAR plain-ASCII skip loop and returns false whenever
 * procedural blocks, client directives (DELIMITER/GO/SET TERM/SET MODE),
 * unclosed quotes/comments/parentheses, or dialect-specific executable comments
 * require the full script splitter.
 */
bool scanSimpleStatementBoundaries(std::string_view sql,
                                   const DialectLexicalFlags &flags,
                                   std::vector<FastStatementSpan> &out);

} // namespace quesail::sql::lexical
