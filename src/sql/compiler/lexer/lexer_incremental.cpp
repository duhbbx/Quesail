// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/incremental_lexer.hpp"

#include "parser.hpp"
#include "quesail/sql/alternative_quote.hpp"
#include "quesail/sql/compiler/compilation.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/lexical_rules.hpp"
#include "../../source_prefix.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace quesail::sql::compiler {
namespace {

bool isAsciiAlpha(unsigned char c) noexcept {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 128;
}

bool isAsciiDigit(unsigned char c) noexcept {
  return c >= '0' && c <= '9';
}

bool isLineSpace(unsigned char c) noexcept {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

bool isMySqlDashComment(std::string_view text, std::size_t pos) noexcept {
  if (pos + 2 > text.size() || text[pos] != '-' || text[pos + 1] != '-') return false;
  if (pos + 2 == text.size()) return true;
  const unsigned char next = static_cast<unsigned char>(text[pos + 2]);
  return next == ' ' || next == '\t' || next == '\n' || next == '\r' || next == '\f' ||
         next == '\v';
}

bool supportsNestedComments(const DialectLexerTraits &lex) noexcept {
  return lex.isPostgres || lex.isSqlServer || lex.isSparkSql ||
         lex.isSqlAnywhere || lex.isH2 || lex.isMonetDb;
}

bool supportsNewlineStringContinuation(const DialectLexerTraits &lex,
                                       const LanguageOptions &options) noexcept {
  const bool pgContinuation =
      lex.isPostgres &&
      (options.extension == SqlExtension::CockroachDb ||
       usesCoreSqlGrammar(options.extension) ||
       lex.isFireboltFamily ||
       options.extension == SqlExtension::Yellowbrick);
  return pgContinuation || lex.isH2 || lex.isFirebird || lex.isMonetDb;
}

bool hasUtf8Bom(std::string_view text) noexcept {
  return text.size() >= 3 &&
         static_cast<unsigned char>(text[0]) == 0xEF &&
         static_cast<unsigned char>(text[1]) == 0xBB &&
         static_cast<unsigned char>(text[2]) == 0xBF;
}

bool containsAsciiCaseInsensitive(std::string_view haystack, std::string_view needle) noexcept {
  if (needle.empty() || haystack.size() < needle.size()) return false;
  for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
    bool match = true;
    for (std::size_t j = 0; j < needle.size(); ++j) {
      const unsigned char a = static_cast<unsigned char>(haystack[i + j]);
      const unsigned char b = static_cast<unsigned char>(needle[j]);
      if (lexical::toAsciiUpperFast(a) != lexical::toAsciiUpperFast(b)) {
        match = false;
        break;
      }
    }
    if (match) return true;
  }
  return false;
}

// Encapsulates line scanning index movement so no naked cursor mutations appear.
class LineStateScanner {
public:
  LineStateScanner(std::string_view lineText,
                   const LexerLineState &entryState,
                   const DialectLexerTraits &lex,
                   const LanguageOptions &options)
      : text_(lineText),
        state_(entryState),
        lex_(lex),
        options_(options),
        nested_(supportsNestedComments(lex)),
        supportsContinuation_(supportsNewlineStringContinuation(lex, options)) {
    state_.nestedComments = nested_;
  }

  LexerLineState run() {
    while (!atEnd()) {
      if (state_.mode == LexerLineMode::Normal) {
        if (state_.pendingStringContinuation) {
          if (!scanContinuationLeader()) {
            state_.pendingStringContinuation = false;
            continue;
          }
          continue;
        }
        scanNormalStep();
      } else {
        resumeOpenToken();
      }
    }
    return state_;
  }

private:
  bool atEnd() const noexcept { return pos_ >= text_.size(); }
  char peek(std::size_t offset = 0) const noexcept {
    return pos_ + offset < text_.size() ? text_[pos_ + offset] : '\0';
  }
  bool remainingAtLeast(std::size_t count) const noexcept {
    return pos_ + count <= text_.size();
  }
  bool matches(std::string_view literal) const noexcept {
    return remainingAtLeast(literal.size()) &&
           text_.compare(pos_, literal.size(), literal) == 0;
  }
  char take() noexcept { return text_[pos_++]; }
  void advance(std::size_t count) noexcept { pos_ += count; }
  void jumpToEnd() noexcept { pos_ = text_.size(); }

  void resetToNormal(bool pendingContinuation = false) noexcept {
    state_.mode = LexerLineMode::Normal;
    state_.commentDepth = 0;
    state_.escapesEnabled = false;
    state_.doubleClose = true;
    state_.keepDoubledQuote = false;
    state_.altQuoteClose = 0;
    state_.stringPrefix = 0;
    state_.dollarTag.clear();
    state_.pendingStringContinuation = pendingContinuation;
  }

  void skipLineComment() noexcept {
    const bool nativeMySql = lex_.isNativeMySql;
    while (!atEnd() && peek() != '\n') {
      if (peek() == '\r' && (!nativeMySql || (remainingAtLeast(2) && peek(1) == '\n'))) break;
      advance(1);
    }
  }

  bool scanContinuationLeader() noexcept {
    const unsigned char ch = static_cast<unsigned char>(peek());
    if (isLineSpace(ch) || ((lex_.isPostgres || options_.extension == SqlExtension::ClickHouse) && ch == '\v')) {
      advance(1);
      return true;
    }
    if (peek() == '\'') {
      state_.pendingStringContinuation = false;
      enterQuoted(LexerLineMode::SingleQuote, false, true, 0);
      return true;
    }
    const bool dashComment =
        peek() == '-' && (lex_.isNativeMySql
                              ? isMySqlDashComment(text_, pos_)
                              : matches("--") && (!lex_.isMySql || pos_ + 2 == text_.size() ||
                                                  isLineSpace(static_cast<unsigned char>(peek(2)))));
    if (dashComment || ((lex_.isMySql || lex_.isGoogleSql || lex_.isMonetDb) && peek() == '#') ||
        ((lex_.isDrill || lex_.isSqlAnywhere || lex_.isH2) && matches("//"))) {
      skipLineComment();
      return true;
    }
    if (matches("/*")) {
      advance(2);
      state_.mode = LexerLineMode::BlockComment;
      state_.commentDepth = 1;
      state_.pendingStringContinuation = true;
      return true;
    }
    return false;
  }

  void enterQuoted(LexerLineMode mode,
                   bool escapesEnabled,
                   bool doubleClose,
                   char prefix,
                   bool keepDoubledQuote = false) noexcept {
    advance(1); // opening delimiter
    state_.mode = mode;
    state_.commentDepth = 0;
    state_.escapesEnabled = escapesEnabled;
    state_.doubleClose = doubleClose;
    state_.keepDoubledQuote = keepDoubledQuote;
    state_.altQuoteClose = 0;
    state_.stringPrefix = prefix;
    state_.dollarTag.clear();
    state_.pendingStringContinuation = false;
  }

  void scanBlockComment() noexcept {
    while (!atEnd()) {
      if (nested_ && matches("/*")) {
        ++state_.commentDepth;
        advance(2);
      } else if (matches("*/")) {
        advance(2);
        if (!nested_ || state_.commentDepth <= 1) {
          const bool keepCont = state_.pendingStringContinuation;
          resetToNormal(keepCont);
          return;
        }
        --state_.commentDepth;
      } else {
        advance(1);
      }
    }
  }

  void scanDelimited(char closeChar, bool markContinuationOnClose) noexcept {
    while (!atEnd()) {
      const char ch = take();
      if (ch == '\\' && state_.escapesEnabled) {
        if (!atEnd()) advance(1);
        continue;
      }
      if (ch == closeChar) {
        if (state_.doubleClose && !atEnd() && peek() == closeChar &&
            !(lex_.isSqlite && closeChar == ']')) {
          advance(1);
          continue;
        }
        resetToNormal(markContinuationOnClose && supportsContinuation_);
        return;
      }
    }
  }

  void scanDollarQuote() noexcept {
    if (state_.dollarTag.empty()) {
      resetToNormal(false);
      return;
    }
    const std::size_t close = text_.find(state_.dollarTag, pos_);
    if (close == std::string_view::npos) {
      jumpToEnd();
      return;
    }
    pos_ = close + state_.dollarTag.size();
    resetToNormal(false);
  }

  void scanAlternativeQuote() noexcept {
    while (!atEnd()) {
      const char ch = take();
      if (ch == state_.altQuoteClose && !atEnd() && peek() == '\'') {
        advance(1);
        resetToNormal(false);
        return;
      }
    }
  }

  void scanYdbMultiLineString() noexcept {
    while (!atEnd()) {
      if (matches("@@@@")) {
        advance(4);
      } else if (matches("@@")) {
        advance(2);
        resetToNormal(false);
        return;
      } else {
        advance(1);
      }
    }
  }

  void resumeOpenToken() noexcept {
    switch (state_.mode) {
    case LexerLineMode::Normal:
      return;
    case LexerLineMode::BlockComment:
      scanBlockComment();
      return;
    case LexerLineMode::SingleQuote:
      scanDelimited('\'', true);
      return;
    case LexerLineMode::DoubleQuote:
      scanDelimited('"', false);
      return;
    case LexerLineMode::BacktickQuote:
      scanDelimited('`', false);
      return;
    case LexerLineMode::BracketQuote:
      scanDelimited(']', false);
      return;
    case LexerLineMode::DollarQuote:
      scanDollarQuote();
      return;
    case LexerLineMode::AlternativeQuote:
      scanAlternativeQuote();
      return;
    case LexerLineMode::RawOrNCharString:
      scanDelimited('\'', state_.stringPrefix == 'e' || state_.stringPrefix == 'E');
      return;
    case LexerLineMode::HexOrBitString:
      scanDelimited('\'', lex_.isPostgres || lex_.isFirebird);
      return;
    case LexerLineMode::YdbMultiLineString:
      scanYdbMultiLineString();
      return;
    }
  }

  bool tryScanDollarConstruct() {
    const bool pg = lex_.isPostgres;
    const bool h2 = lex_.isH2;
    const bool snowflake = lex_.isSnowflake;
    const bool databend = lex_.isDatabend;
    const bool databricks = options_.extension == SqlExtension::DatabricksSql;
    if (lex_.isCassandra && matches("$$")) {
      advance(2);
      state_.mode = LexerLineMode::DollarQuote;
      state_.dollarTag = "$$";
      scanDollarQuote();
      return true;
    }
    if (databricks && matches("${")) {
      const std::size_t close = text_.find('}', pos_ + 2);
      if (close != std::string_view::npos) {
        pos_ = close + 1;
        return true;
      }
    }
    if (pg || ((h2 || snowflake || databend) && matches("$$")) ||
        (databricks && remainingAtLeast(2) &&
         (peek(1) == '$' || isAsciiAlpha(static_cast<unsigned char>(peek(1)))))) {
      if (remainingAtLeast(2) && isAsciiDigit(static_cast<unsigned char>(peek(1)))) {
        advance(2);
        while (!atEnd() && isAsciiDigit(static_cast<unsigned char>(peek()))) advance(1);
        return true;
      }
      std::size_t end = pos_ + 1;
      if (end < text_.size() && isAsciiAlpha(static_cast<unsigned char>(text_[end]))) {
        while (end < text_.size() &&
               (isAsciiAlpha(static_cast<unsigned char>(text_[end])) ||
                isAsciiDigit(static_cast<unsigned char>(text_[end])))) {
          ++end;
        }
      }
      if (end < text_.size() && text_[end] == '$') {
        const std::string_view tag = text_.substr(pos_, end - pos_ + 1);
        pos_ = end + 1;
        state_.mode = LexerLineMode::DollarQuote;
        state_.dollarTag.assign(tag.data(), tag.size());
        scanDollarQuote();
        return true;
      }
    }
    return false;
  }

  void scanNormalStep() {
    const unsigned char u = static_cast<unsigned char>(peek());
    const char ch = static_cast<char>(u);
    if (isLineSpace(u) || ((lex_.isPostgres || options_.extension == SqlExtension::ClickHouse) && ch == '\v')) {
      advance(1);
      return;
    }
    if (lex_.isYdb && matches("@@")) {
      advance(2);
      state_.mode = LexerLineMode::YdbMultiLineString;
      scanYdbMultiLineString();
      return;
    }
    const bool dashComment =
        ch == '-' && (lex_.isNativeMySql
                          ? isMySqlDashComment(text_, pos_)
                          : matches("--") && (!lex_.isMySql || pos_ + 2 == text_.size() ||
                                              isLineSpace(static_cast<unsigned char>(peek(2)))));
    if (dashComment || ((lex_.isMySql || lex_.isGoogleSql || lex_.isMonetDb) && ch == '#') ||
        ((lex_.isDrill || lex_.isSqlAnywhere || lex_.isH2) && matches("//"))) {
      skipLineComment();
      return;
    }
    if (matches("/*")) {
      advance(2);
      state_.mode = LexerLineMode::BlockComment;
      state_.commentDepth = 1;
      state_.pendingStringContinuation = false;
      scanBlockComment();
      return;
    }
    if (ch == '$' && tryScanDollarConstruct()) {
      return;
    }
    if (lex_.supportsAlternativeQuote) {
      const std::size_t delim =
          ::quesail::sql::detail::alternativeQuoteOffset(text_.substr(pos_), lex_.isOracle);
      if (delim > 0) {
        const auto quote = ::quesail::sql::detail::alternativeQuote(text_.substr(pos_), delim);
        const char open = text_[pos_ + delim];
        if (!isLineSpace(static_cast<unsigned char>(open)) && open != '\'' &&
            quote.terminator.size() >= 2) {
          pos_ += quote.payloadOffset;
          state_.mode = LexerLineMode::AlternativeQuote;
          state_.altQuoteClose = quote.terminator[0];
          scanAlternativeQuote();
          return;
        }
      }
    }
    if ((lex_.isH2 || lex_.isMonetDb || (lex_.isPostgres && options_.extension == SqlExtension::None)) &&
        remainingAtLeast(3) && (ch == 'u' || ch == 'U') && peek(1) == '&' &&
        (peek(2) == '\'' || peek(2) == '"')) {
      const char delim = peek(2);
      advance(2);
      enterQuoted(delim == '\'' ? LexerLineMode::SingleQuote : LexerLineMode::DoubleQuote,
                  false, true, 'u');
      resumeOpenToken();
      return;
    }
    if (remainingAtLeast(2) && peek(1) == '\'') {
      if ((lex_.isMonetDb && (ch == 'e' || ch == 'E' || ch == 'r' || ch == 'R')) ||
          ((lex_.isPostgres || lex_.isH2) && (ch == 'e' || ch == 'E')) ||
          ((lex_.isSqlServer || lex_.isSqlAnywhere || lex_.isH2 || lex_.isOracle) &&
           (ch == 'n' || ch == 'N'))) {
        const bool escapes = (ch == 'e' || ch == 'E') && (lex_.isPostgres || lex_.isH2 || lex_.isMonetDb);
        advance(1); // prefix char
        enterQuoted(LexerLineMode::RawOrNCharString, escapes, true, ch);
        resumeOpenToken();
        return;
      }
      if (((lex_.isMonetDb || lex_.isFirebird || lex_.supportsHexBlobXQuote || lex_.isMySql ||
            (lex_.isPostgres && options_.extension == SqlExtension::None)) &&
           (ch == 'x' || ch == 'X')) ||
          (((lex_.isMySql || lex_.isPostgres) && (ch == 'b' || ch == 'B')))) {
        const bool escapes = lex_.isPostgres && options_.extension == SqlExtension::CockroachDb && ch == 'b';
        advance(1); // prefix char
        enterQuoted(LexerLineMode::HexOrBitString, escapes, false, ch);
        resumeOpenToken();
        return;
      }
    }
    if (ch == '\'') {
      const bool escapes =
          lex_.isMonetDb || (lex_.isYdb && !options_.ydbAnsiLexer) ||
          lex_.isSnowflake || lex_.isDatabend ||
          (lex_.isCubrid && options_.cubridBackslashEscapes) ||
          (lex_.isMySql && !options_.mysqlNoBackslashEscapes);
      enterQuoted(LexerLineMode::SingleQuote, escapes, true, 0);
      resumeOpenToken();
      return;
    }
    if (ch == '"') {
      const bool identifier =
          lex_.isSqlAnywhere ? options_.sqlAnywhereQuotedIdentifier :
          lex_.isCubrid ? options_.cubridAnsiQuotes :
          lex_.isYdb ? options_.ydbAnsiLexer :
          lex_.isSqlServer ? options_.tsqlQuotedIdentifier() :
          lex_.supportsDoubleQuoteIdentByDefault &&
              (!lex_.isMySql || options_.mysqlAnsiIdentifiers());
      const bool escapes =
          lex_.isGoogleSql || lex_.isSparkSql || lex_.isCouchbase ||
          (lex_.isYdb && !identifier) ||
          (lex_.isCubrid && !identifier && options_.cubridBackslashEscapes) ||
          (lex_.isMySql && !identifier && !options_.mysqlNoBackslashEscapes);
      if (lex_.isFlink) {
        advance(1);
        return;
      }
      enterQuoted(LexerLineMode::DoubleQuote, escapes, true, 0);
      resumeOpenToken();
      return;
    }
    if (ch == '`' && (lex_.supportsBacktickIdentifier || lex_.isH2 || lex_.isDatabend ||
                      options_.extension == SqlExtension::Athena || lex_.isDrill ||
                      lex_.isCouchbase || lex_.isSparkSql || lex_.isGoogleSql)) {
      const bool escapes = lex_.isYdb && !options_.ydbAnsiLexer;
      enterQuoted(LexerLineMode::BacktickQuote, escapes, true, 0);
      resumeOpenToken();
      return;
    }
    if (ch == '[' && (lex_.supportsBracketIdentifier ||
                      (lex_.isDrill && options_.drillQuotingState.effective(options_.drillIdentifierQuote) ==
                                           DrillIdentifierQuote::Bracket))) {
      enterQuoted(LexerLineMode::BracketQuote, false, !lex_.isSqlite, 0);
      resumeOpenToken();
      return;
    }
    advance(1);
  }

  std::string_view text_;
  LexerLineState state_;
  const DialectLexerTraits &lex_;
  const LanguageOptions &options_;
  bool nested_ = false;
  bool supportsContinuation_ = false;
  std::size_t pos_ = 0;
};

} // namespace

LexerLineState IncrementalLexerSession::scanLineState(std::string_view lineText,
                                                      const LexerLineState &entryState,
                                                      Dialect dialect,
                                                      const LanguageOptions &options) {
  const DialectLexerTraits lex = lexerDialectTraits(DialectProfile{dialect, options.extension});
  LineStateScanner scanner(lineText, entryState, lex, options);
  return scanner.run();
}

void IncrementalLexerSession::splitRangeIntoLines(
    std::string_view text,
    std::size_t baseOffset,
    bool includeTrailingEmpty,
    std::vector<std::pair<std::size_t, std::size_t>> &out) const {
  out.clear();
  std::size_t start = 0;
  const char *data = text.data();
  const std::size_t size = text.size();
  while (start < size) {
    const void *nl = std::memchr(data + start, '\n', size - start);
    if (!nl) {
      out.emplace_back(baseOffset + start, baseOffset + size);
      return;
    }
    const std::size_t end = static_cast<std::size_t>(static_cast<const char *>(nl) - data) + 1;
    out.emplace_back(baseOffset + start, baseOffset + end);
    start = end;
  }
  if (includeTrailingEmpty || out.empty()) {
    out.emplace_back(baseOffset + size, baseOffset + size);
  }
}

std::size_t IncrementalLexerSession::findLineForOffset(std::size_t offset) const noexcept {
  if (lines_.empty()) return 0;
  if (offset >= lines_.back().end) return lines_.size() - 1;
  auto it = std::upper_bound(
      lines_.begin(), lines_.end(), offset,
      [](std::size_t off, const LineEntry &entry) { return off < entry.begin; });
  if (it == lines_.begin()) return 0;
  --it;
  return static_cast<std::size_t>(it - lines_.begin());
}

void IncrementalLexerSession::lexSpanInto(std::string_view fullSource,
                                          std::size_t spanBegin,
                                          std::size_t spanEnd,
                                          std::vector<Token> &outTokens,
                                          std::vector<Diagnostic> &outDiagnostics,
                                          std::optional<std::size_t> &outUnfinished) const {
  outTokens.clear();
  outDiagnostics.clear();
  outUnfinished.reset();

  const std::string_view slice = fullSource.substr(spanBegin, spanEnd - spanBegin);
  Compilation comp(dialect_, std::string(slice), options_, "<incremental>");
  outUnfinished = lex(comp, opaqueComments_, recoverSymbols_);
  if (outUnfinished) *outUnfinished += spanBegin;

  outTokens.reserve(comp.tokens.size());
  for (auto &tok : comp.tokens) {
    tok.range.begin += spanBegin;
    tok.range.end += spanBegin;
    outTokens.push_back(std::move(tok));
  }
  outDiagnostics.reserve(comp.diagnostics.size());
  for (auto &diag : comp.diagnostics) {
    diag.range.begin += spanBegin;
    diag.range.end += spanBegin;
    outDiagnostics.push_back(std::move(diag));
  }
}

bool IncrementalLexerSession::needsStatementBoundaryExpansion() const noexcept {
  const DialectLexerTraits lex = lexerDialectTraits(DialectProfile{dialect_, options_.extension});
  return lex.isMySql || lex.isH2 || lex.isDrill ||
         options_.extension == SqlExtension::Athena ||
         options_.extension == SqlExtension::ClickHouse;
}

bool IncrementalLexerSession::requiresFullFallback(std::string_view spanText) const noexcept {
  const DialectLexerTraits lex = lexerDialectTraits(DialectProfile{dialect_, options_.extension});
  if (lex.isH2 && containsAsciiCaseInsensitive(spanText, "MODE")) return true;
  if (lex.isDrill && containsAsciiCaseInsensitive(spanText, "QUOTING")) return true;
  if (lex.isYdb && spanText.find("--!ansi_lexer") != std::string_view::npos) return true;
  return false;
}

std::size_t IncrementalLexerSession::expandStartForStatementState(std::string_view updatedSource,
                                                                  std::size_t startLine) const {
  if (!needsStatementBoundaryExpansion()) return startLine;
  std::size_t line = startLine;
  while (line > 0) {
    const LineEntry &prev = lines_[line - 1];
    if (!prev.endState.isNormal()) {
      --line;
      continue;
    }
    const std::string_view prevText = updatedSource.substr(prev.begin, prev.end - prev.begin);
    if (prevText.find(';') != std::string_view::npos) break;
    // Empty/whitespace-only line does not reset statement state; keep walking up
    // only while within the same multi-line statement.
    bool hasCode = false;
    for (unsigned char ch : prevText) {
      if (!isLineSpace(ch)) {
        hasCode = true;
        break;
      }
    }
    if (!hasCode) {
      --line;
      continue;
    }
    --line;
  }
  return line;
}

void IncrementalLexerSession::assignLineTokenRanges(std::size_t firstLine,
                                                    std::size_t lastLine,
                                                    std::size_t tokenOffset,
                                                    std::size_t tokenCount) {
  std::size_t line = firstLine;
  std::size_t cursor = tokenOffset;
  const std::size_t tokenEnd = tokenOffset + tokenCount;
  while (line <= lastLine) {
    lines_[line].tokenBegin = cursor;
    lines_[line].tokenCount = 0;
    const std::size_t lineEnd = lines_[line].end;
    const bool isLast = (line == lastLine);
    while (cursor < tokenEnd && tokens_[cursor].kind != TokenKind::End) {
      const std::size_t tokStart = tokens_[cursor].range.begin;
      if (!isLast && tokStart >= lineEnd) break;
      ++lines_[line].tokenCount;
      ++cursor;
    }
    ++line;
  }
}

IncrementalLexStats IncrementalLexerSession::rebuildFull(std::string_view source, bool fullFallback) {
  sourceSize_ = source.size();
  lines_.clear();
  tokens_.clear();
  diagnostics_.clear();
  unfinishedIdentifier_.reset();
  firstDiagnosticLine_.reset();

  std::vector<std::pair<std::size_t, std::size_t>> ranges;
  splitRangeIntoLines(source, 0, true, ranges);
  lines_.reserve(ranges.size());

  const DialectLexerTraits lex = lexerDialectTraits(DialectProfile{dialect_, options_.extension});
  LexerLineState state;
  state.nestedComments = supportsNestedComments(lex);
  for (const auto &r : ranges) {
    LineEntry entry;
    entry.begin = r.first;
    entry.end = r.second;
    const std::string_view lineText = source.substr(r.first, r.second - r.first);
    state = LineStateScanner(lineText, state, lex, options_).run();
    entry.endState = state;
    lines_.push_back(std::move(entry));
  }

  lexSpanInto(source, 0, source.size(), tokens_, diagnostics_, unfinishedIdentifier_);
  const std::size_t nonEndCount =
      (!tokens_.empty() && tokens_.back().kind == TokenKind::End) ? tokens_.size() - 1 : tokens_.size();
  if (!lines_.empty()) {
    assignLineTokenRanges(0, lines_.size() - 1, 0, nonEndCount);
  }
  if (!diagnostics_.empty()) {
    const std::size_t diagLine = findLineForOffset(diagnostics_.front().range.begin);
    firstDiagnosticLine_ = diagLine;
    lines_[diagLine].hasDiagnostic = true;
  }

  lastStats_.totalLines = lines_.size();
  lastStats_.reusedLines = 0;
  lastStats_.relexedLines = lines_.size();
  lastStats_.convergedLine = lines_.empty() ? 0 : lines_.size() - 1;
  lastStats_.fullFallback = fullFallback;
  return lastStats_;
}

IncrementalLexStats IncrementalLexerSession::reset(Dialect dialect,
                                                   LanguageOptions options,
                                                   std::string_view source,
                                                   bool opaqueComments,
                                                   bool recoverSymbols) {
  dialect_ = dialect;
  options_ = std::move(options);
  opaqueComments_ = opaqueComments;
  recoverSymbols_ = recoverSymbols;
  return rebuildFull(source, false);
}

IncrementalLexStats IncrementalLexerSession::applyEdit(std::size_t editStart,
                                                       std::size_t oldEnd,
                                                       std::string_view newText,
                                                       std::string_view updatedSource) {
  if (lines_.empty() || editStart > oldEnd || oldEnd > sourceSize_ ||
      sourceSize_ - (oldEnd - editStart) + newText.size() != updatedSource.size()) {
    return rebuildFull(updatedSource, true);
  }

  // If the edited region touches H2 SET MODE, Drill QUOTING, or YDB pragma,
  // cross-statement lexing modes can change for the rest of the script.
  const std::size_t firstLine = findLineForOffset(editStart);
  const std::size_t oldLastLine = findLineForOffset(oldEnd);
  const std::size_t regionBegin = lines_[firstLine].begin;
  const std::size_t oldRegionEnd = lines_[oldLastLine].end;
  const std::ptrdiff_t byteDelta =
      static_cast<std::ptrdiff_t>(newText.size()) - static_cast<std::ptrdiff_t>(oldEnd - editStart);
  const std::size_t newRegionEnd =
      static_cast<std::size_t>(static_cast<std::ptrdiff_t>(oldRegionEnd) + byteDelta);

  const std::string_view newRegionText = updatedSource.substr(regionBegin, newRegionEnd - regionBegin);
  if (requiresFullFallback(newRegionText) || requiresFullFallback(newText)) {
    return rebuildFull(updatedSource, true);
  }

  // Re-split only the edited line span [regionBegin, newRegionEnd).
  const bool includesEof = (oldLastLine + 1 >= lines_.size());
  std::vector<std::pair<std::size_t, std::size_t>> newLineRanges;
  splitRangeIntoLines(newRegionText, regionBegin, includesEof, newLineRanges);

  const std::size_t oldSpanLineCount = oldLastLine - firstLine + 1;
  const std::size_t newSpanLineCount = newLineRanges.size();

  // Save old end-states of the untouched suffix lines? We keep them directly in lines_
  // and update in-place after splicing.
  std::vector<LineEntry> replacement;
  replacement.reserve(newSpanLineCount);
  for (const auto &r : newLineRanges) {
    LineEntry entry;
    entry.begin = r.first;
    entry.end = r.second;
    replacement.push_back(std::move(entry));
  }
  const LexerLineState oldRegionEndState = lines_[oldLastLine].endState;
  const std::size_t oldFirstLineTokenBegin = lines_[firstLine].tokenBegin;

  // Save the diagnostic state before mutating lines_ so we know whether an edit
  // could have repaired an earlier error whose suffix tokens were never cached.
  const std::optional<std::size_t> prevFirstDiagLine = firstDiagnosticLine_;

  // Splice line table.
  const std::size_t oldSuffixTokenStart =
      (oldLastLine + 1 < lines_.size())
          ? lines_[oldLastLine + 1].tokenBegin
          : ((!tokens_.empty() && tokens_.back().kind == TokenKind::End) ? tokens_.size() - 1 : tokens_.size());

  const std::size_t suffixStartOld = firstLine + oldSpanLineCount;
  if (newSpanLineCount != oldSpanLineCount) {
    if (newSpanLineCount > oldSpanLineCount) {
      lines_.insert(lines_.begin() + static_cast<std::ptrdiff_t>(suffixStartOld),
                    newSpanLineCount - oldSpanLineCount, LineEntry{});
    } else {
      lines_.erase(lines_.begin() + static_cast<std::ptrdiff_t>(firstLine + newSpanLineCount),
                   lines_.begin() + static_cast<std::ptrdiff_t>(suffixStartOld));
    }
  }
  for (std::size_t k = 0; k < newSpanLineCount; ++k) {
    lines_[firstLine + k] = std::move(replacement[k]);
  }
  const std::size_t newLastEditedLine = firstLine + newSpanLineCount - 1;

  // Shift byte offsets of suffix lines (zero work for tail edits).
  if (byteDelta != 0) {
    for (std::size_t idx = newLastEditedLine + 1; idx < lines_.size(); ++idx) {
      lines_[idx].begin = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(lines_[idx].begin) + byteDelta);
      lines_[idx].end = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(lines_[idx].end) + byteDelta);
    }
  }
  sourceSize_ = updatedSource.size();

  // Propagate LexerLineState from firstLine until it converges with cached state.
  const DialectLexerTraits lex = lexerDialectTraits(DialectProfile{dialect_, options_.extension});
  LexerLineState state;
  if (firstLine > 0) {
    state = lines_[firstLine - 1].endState;
  } else {
    state.nestedComments = supportsNestedComments(lex);
  }

  std::size_t relexedCount = 0;
  std::size_t convergedLine = newLastEditedLine;
  for (std::size_t idx = firstLine; idx < lines_.size(); ++idx) {
    const std::string_view lineText =
        updatedSource.substr(lines_[idx].begin, lines_[idx].end - lines_[idx].begin);
    const LexerLineState prevEndState =
        (idx < newLastEditedLine) ? LexerLineState{} :
        (idx == newLastEditedLine) ? oldRegionEndState : lines_[idx].endState;
    state = LineStateScanner(lineText, state, lex, options_).run();
    lines_[idx].endState = state;
    lines_[idx].hasDiagnostic = false;
    ++relexedCount;
    convergedLine = idx;
    if (idx >= newLastEditedLine && state == prevEndState) {
      break;
    }
  }

  // Expand token refresh span only when crossing an open multi-line construct
  // or a dialect whose statement-local prefix state spans lines.
  std::size_t spanStartLine = firstLine;
  while (spanStartLine > 0 && !lines_[spanStartLine - 1].endState.isNormal()) {
    --spanStartLine;
  }
  spanStartLine = expandStartForStatementState(updatedSource, spanStartLine);

  std::size_t spanEndLine = convergedLine;
  while (spanEndLine + 1 < lines_.size() && !lines_[spanEndLine].endState.isNormal()) {
    ++spanEndLine;
  }

  // If a prior diagnostic lies strictly before spanStartLine, full lex() stops there.
  if (prevFirstDiagLine && *prevFirstDiagLine < spanStartLine) {
    lastStats_.totalLines = lines_.size();
    lastStats_.relexedLines = relexedCount;
    lastStats_.reusedLines = lines_.size() >= relexedCount ? lines_.size() - relexedCount : 0;
    lastStats_.convergedLine = convergedLine;
    lastStats_.fullFallback = false;
    return lastStats_;
  }
  const std::optional<std::size_t> shiftedPrevDiagLine =
      prevFirstDiagLine
          ? std::optional<std::size_t>(
                *prevFirstDiagLine < firstLine
                    ? *prevFirstDiagLine
                    : (*prevFirstDiagLine <= oldLastLine
                           ? newLastEditedLine
                           : static_cast<std::size_t>(
                                 static_cast<std::ptrdiff_t>(*prevFirstDiagLine) +
                                 static_cast<std::ptrdiff_t>(newSpanLineCount) -
                                 static_cast<std::ptrdiff_t>(oldSpanLineCount))))
          : std::nullopt;
  // If a prior diagnostic was inside, repaired by, or overtaken by the edit span,
  // lines past the old diagnostic had no cached tokens, so expand to EOF.
  const bool repairPastPreviousDiag =
      prevFirstDiagLine && (*prevFirstDiagLine <= oldLastLine ||
                            *shiftedPrevDiagLine <= spanEndLine);
  if (repairPastPreviousDiag) {
    spanEndLine = lines_.size() - 1;
  }

  const std::size_t spanBegin = lines_[spanStartLine].begin;
  const std::size_t spanEnd = lines_[spanEndLine].end;

  // Rare BOM appearing mid-file after an edit: fall back to full lex for exact parity.
  if (spanBegin > 0 && hasUtf8Bom(updatedSource.substr(spanBegin, spanEnd - spanBegin))) {
    return rebuildFull(updatedSource, true);
  }

  // Compute exact token slice indices in the old tokens_ buffer.
  const std::size_t prefixTokenEnd =
      (spanStartLine == firstLine) ? oldFirstLineTokenBegin : lines_[spanStartLine].tokenBegin;
  const std::size_t oldTotalNonEnd =
      (!tokens_.empty() && tokens_.back().kind == TokenKind::End) ? tokens_.size() - 1 : tokens_.size();
  const std::size_t suffixTokenBegin =
      (spanEndLine + 1 < lines_.size())
          ? (spanEndLine <= newLastEditedLine ? oldSuffixTokenStart : lines_[spanEndLine + 1].tokenBegin)
          : oldTotalNonEnd;

  std::vector<Token> spanTokens;
  std::vector<Diagnostic> spanDiags;
  std::optional<std::size_t> spanUnfinished;
  lexSpanInto(updatedSource, spanBegin, spanEnd, spanTokens, spanDiags, spanUnfinished);

  const std::size_t spanNonEndCount =
      (!spanTokens.empty() && spanTokens.back().kind == TokenKind::End)
          ? spanTokens.size() - 1
          : spanTokens.size();
  const Token endToken =
      (!spanTokens.empty() && spanTokens.back().kind == TokenKind::End)
          ? spanTokens.back()
          : Token{TokenKind::End, {updatedSource.size(), updatedSource.size()}, ""};

  const bool isTailEdit = (spanEndLine + 1 >= lines_.size());
  const bool hadSuffixDiag =
      !repairPastPreviousDiag && shiftedPrevDiagLine.has_value() &&
      *shiftedPrevDiagLine > spanEndLine;

  if (isTailEdit || !spanDiags.empty()) {
    tokens_.resize(prefixTokenEnd);
    tokens_.reserve(prefixTokenEnd + spanNonEndCount + 1);
    for (std::size_t t = 0; t < spanNonEndCount; ++t) {
      tokens_.push_back(std::move(spanTokens[t]));
    }
    tokens_.push_back(endToken);
    assignLineTokenRanges(spanStartLine, spanEndLine, prefixTokenEnd, spanNonEndCount);

    diagnostics_ = std::move(spanDiags);
    unfinishedIdentifier_ = spanUnfinished;
    if (!diagnostics_.empty()) {
      const std::size_t diagLine = findLineForOffset(diagnostics_.front().range.begin);
      firstDiagnosticLine_ = diagLine;
      lines_[diagLine].hasDiagnostic = true;
    } else {
      firstDiagnosticLine_.reset();
    }
  } else {
    // Mid-file edit with preserved suffix tokens.
    const std::size_t suffixCount =
        suffixTokenBegin <= oldTotalNonEnd ? oldTotalNonEnd - suffixTokenBegin : 0;
    const std::ptrdiff_t tokenCountDelta =
        static_cast<std::ptrdiff_t>(prefixTokenEnd + spanNonEndCount) -
        static_cast<std::ptrdiff_t>(suffixTokenBegin);

    if (hadSuffixDiag && !diagnostics_.empty()) {
      // Shift existing suffix diagnostic offset.
      for (auto &d : diagnostics_) {
        d.range.begin = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(d.range.begin) + byteDelta);
        d.range.end = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(d.range.end) + byteDelta);
      }
      if (unfinishedIdentifier_) {
        *unfinishedIdentifier_ = static_cast<std::size_t>(
            static_cast<std::ptrdiff_t>(*unfinishedIdentifier_) + byteDelta);
      }
      firstDiagnosticLine_ = findLineForOffset(diagnostics_.front().range.begin);
    } else if (!hadSuffixDiag) {
      diagnostics_.clear();
      unfinishedIdentifier_.reset();
      firstDiagnosticLine_.reset();
    }

    Token oldEndToken = (!tokens_.empty() && tokens_.back().kind == TokenKind::End)
                            ? std::move(tokens_.back())
                            : Token{TokenKind::End, {updatedSource.size(), updatedSource.size()}, ""};
    if (byteDelta != 0) {
      oldEndToken.range.begin = static_cast<std::size_t>(
          static_cast<std::ptrdiff_t>(oldEndToken.range.begin) + byteDelta);
      oldEndToken.range.end = static_cast<std::size_t>(
          static_cast<std::ptrdiff_t>(oldEndToken.range.end) + byteDelta);
    }

    std::vector<Token> updated;
    updated.reserve(prefixTokenEnd + spanNonEndCount + suffixCount + 1);
    for (std::size_t t = 0; t < prefixTokenEnd; ++t) {
      updated.push_back(std::move(tokens_[t]));
    }
    for (std::size_t t = 0; t < spanNonEndCount; ++t) {
      updated.push_back(std::move(spanTokens[t]));
    }
    for (std::size_t t = suffixTokenBegin; t < oldTotalNonEnd; ++t) {
      Token tok = std::move(tokens_[t]);
      if (byteDelta != 0) {
        tok.range.begin = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(tok.range.begin) + byteDelta);
        tok.range.end = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(tok.range.end) + byteDelta);
      }
      updated.push_back(std::move(tok));
    }
    updated.push_back(std::move(oldEndToken));
    tokens_ = std::move(updated);

    assignLineTokenRanges(spanStartLine, spanEndLine, prefixTokenEnd, spanNonEndCount);
    if (tokenCountDelta != 0) {
      for (std::size_t idx = spanEndLine + 1; idx < lines_.size(); ++idx) {
        lines_[idx].tokenBegin = static_cast<std::size_t>(
            static_cast<std::ptrdiff_t>(lines_[idx].tokenBegin) + tokenCountDelta);
      }
    }
  }

  lastStats_.totalLines = lines_.size();
  lastStats_.relexedLines = relexedCount;
  lastStats_.reusedLines = lines_.size() >= relexedCount ? lines_.size() - relexedCount : 0;
  lastStats_.convergedLine = convergedLine;
  lastStats_.fullFallback = false;
  return lastStats_;
}

IncrementalLexResult IncrementalLexerSession::applyEditWithTokens(std::size_t editStart,
                                                                  std::size_t oldEnd,
                                                                  std::string_view newText,
                                                                  std::string_view updatedSource) {
  IncrementalLexResult result;
  result.stats = applyEdit(editStart, oldEnd, newText, updatedSource);
  result.tokens = tokens_;
  result.diagnostics = diagnostics_;
  result.unfinishedIdentifier = unfinishedIdentifier_;
  return result;
}

} // namespace quesail::sql::compiler
