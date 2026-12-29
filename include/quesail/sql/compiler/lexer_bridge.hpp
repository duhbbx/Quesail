// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_kind.hpp"
#include "quesail/sql/lexical_rules.hpp"
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler::lexer_bridge {

// Single source of truth for lexical, delimiter, and compound-statement rules
// shared by the client lexer/splitter (src/sql/lexer.cpp, src/sql/script.cpp)
// and the SQL syntax library (quesail_sql_syntax). Strictly Qt-free and C++17.

using LexicalFlags = lexical::DialectLexicalFlags;

enum class BridgeTokenKind { Word, Number, String, Identifier, Comment, Symbol };

struct BridgeToken {
  BridgeTokenKind kind = BridgeTokenKind::Symbol;
  std::size_t begin = 0;
  std::size_t end = 0;
  bool h2BracketIdentifiers = false;
};

enum class BridgeDiagKind {
  UnterminatedBlockComment,
  UnterminatedDollarQuote,
  UnterminatedQuote,
  UnterminatedAlternativeQuote,
  InvalidClickHouseHash,
};

struct BridgeDiagnostic {
  std::size_t offset = 0;
  BridgeDiagKind kind = BridgeDiagKind::UnterminatedQuote;
};

struct BridgeLexResult {
  std::vector<BridgeToken> tokens;
  std::vector<BridgeDiagnostic> diagnostics;
};

// Optional callback invoked at the start of physical lines outside comments and
// quoted literals. Returning true consumes the line without lexing it.
using ClientLineCallback = bool (*)(void *userData, std::size_t begin, std::size_t end);

// --- Character, case & line utilities (ASCII, locale-independent) ---
bool isAsciiSpace(unsigned char c) noexcept;
bool isAllAsciiSpace(std::string_view text) noexcept;
bool isWordStart(unsigned char c) noexcept;
bool isWordPart(unsigned char c) noexcept;
std::string toAsciiUpper(std::string_view text);
bool iequalsAscii(std::string_view a, std::string_view b) noexcept;
std::string_view trimAsciiSpace(std::string_view text) noexcept;
std::size_t skipUtf8Bom(std::string_view source) noexcept;
std::size_t lineEnd(std::string_view source, std::size_t begin) noexcept;

// --- Legacy dialect ordinal & single-statement policy bridge ---
struct SingleStatementLexPolicy {
  bool usesCompoundBlock = false;
  bool usesMultiStatementSplitter = false;
  bool rejectsExecutableBangComment = false;
};

DialectProfile profileForLegacyDialectOrdinal(std::size_t ordinal) noexcept;
SingleStatementLexPolicy singleStatementLexPolicy(DialectProfile profile) noexcept;

// --- Shared lexical primitives (wrapping lexical_rules + dialect helpers) ---
LexicalFlags flagsForProfile(DialectProfile profile);

std::size_t scanLineComment(std::string_view source, std::size_t pos,
                            const LexicalFlags &flags);

lexical::ScanResult scanBlockComment(std::string_view source, std::size_t pos,
                                     bool nestedComments);

lexical::ScanResult scanDollarQuote(std::string_view source, std::size_t pos,
                                    bool doubleDollarOnly);

lexical::ScanResult scanQuotedToken(std::string_view source, std::size_t pos,
                                    const LexicalFlags &flags,
                                    bool bracketIdentOverride = false);

struct AlternativeQuoteResult {
  bool matched = false;
  bool closed = true;
  std::size_t payloadBegin = 0;
  std::size_t payloadEnd = 0;
  std::size_t end = 0;
};

// Scans Oracle q'[...]' / nq'[...]' or Firebird q'[...]' alternative quotes.
AlternativeQuoteResult scanAlternativeQuote(std::string_view source, std::size_t pos,
                                            bool oracleSyntax);

std::size_t scanMultiCharOperator(std::string_view source, std::size_t pos,
                                  DialectProfile profile);

// Scans a client-lexer token stream for the given profile (with optional line skipper).
BridgeLexResult lexForClient(std::string_view source, DialectProfile profile,
                             ClientLineCallback lineSkipper = nullptr,
                             void *userData = nullptr);

// --- Delimiter & client-directive scanning / stripping ---
struct DelimiterDirective {
  bool matched = false;
  bool valid = true;
  std::string_view value;
};

DelimiterDirective scanMySqlDelimiterDirective(std::string_view line,
                                               std::string_view currentDelimiter);

bool isSupportedMySqlDelimiter(std::string_view value);
std::size_t mySqlGoWidth(std::string_view source, std::size_t pos);

struct PlSqlSlashDirective {
  bool matched = false;
  bool value = false;
};

PlSqlSlashDirective parsePlSqlUseSlashDirective(std::string_view line);

bool isOracleSlashLine(std::string_view line, bool afterTerminator);

enum class SqlServerGoLineKind { Other, Separator, Unsupported };
SqlServerGoLineKind classifySqlServerGoLine(std::string_view line);
bool isSqlServerGoLine(std::string_view line);

enum class FirebirdTermStatus { Ok, MissingCurrent, InvalidNext };
struct FirebirdTermDirective {
  std::string_view next;
  std::size_t end = 0;
  FirebirdTermStatus status = FirebirdTermStatus::Ok;
};

FirebirdTermDirective scanFirebirdSetTerm(std::string_view source,
                                          std::size_t afterTerm,
                                          std::string_view currentDelimiter);

// Strips trailing Oracle client delimiters (standalone `/` and redundant `;`)
// while preserving internal `;` inside compound PL/SQL units.
std::string stripOracleClientDelimiters(std::string_view source);

// --- Compound statement detection & boundary helpers ---
std::vector<std::string> leadingKeywordWords(std::string_view source,
                                             const std::vector<BridgeToken> &tokens,
                                             std::size_t maxCount = 12);

bool isSimpleDmlPrefix(std::string_view text) noexcept;
bool isFirebirdModulePrefix(const std::vector<std::string> &words);
bool isCompoundPrefix(const std::vector<std::string> &words, DialectProfile profile);
bool isCompoundDefinition(std::string_view source, DialectProfile profile);
bool isCreateTrigger(std::string_view source, DialectProfile profile);
bool isPackageDefinition(std::string_view source, DialectProfile profile);
bool isPackageSpecification(std::string_view source, DialectProfile profile);

bool isPostgresAtomicStart(std::string_view source,
                           const std::vector<BridgeToken> &tokens,
                           std::size_t statementOffset,
                           std::size_t beginIndex);

enum class RoutineBoundaryStatus { NotApplicable, Found, Unterminated };
struct RoutineBoundaryResult {
  RoutineBoundaryStatus status = RoutineBoundaryStatus::NotApplicable;
  std::size_t endOffset = 0;
};

RoutineBoundaryResult scanPostgresRoutineEnd(std::string_view source,
                                             const std::vector<BridgeToken> &tokens,
                                             std::size_t firstIndex,
                                             std::size_t separatorIndex);

bool isVerticaFunctionReturnEnd(std::string_view source,
                                const std::vector<BridgeToken> &tokens,
                                std::size_t statementOffset,
                                std::size_t separatorIndex);

struct SqlServerBatchResult {
  std::vector<std::size_t> batchStarts;
  bool unsupportedGo = false;
};

SqlServerBatchResult findSqlServerControlBatches(std::string_view source,
                                                 const std::vector<BridgeToken> &tokens);

// Tracks nested BEGIN/CASE ... END blocks for Firebird PSQL modules without SET TERM.
struct FirebirdModuleTracker {
  enum class Local { None, Signature, Definition };
  Local local = Local::None;
  std::size_t depth = 0;
  bool body = false;
  bool ended = false;

  void word(std::string_view value, bool localDeclaration) noexcept;
  bool internalSemicolon() noexcept;
};

} // namespace quesail::sql::compiler::lexer_bridge
