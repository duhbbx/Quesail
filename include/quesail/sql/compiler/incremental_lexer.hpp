// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "language_options.hpp"
#include "source.hpp"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace quesail::sql::compiler {

enum class LexerLineMode : std::uint8_t {
  Normal = 0,
  BlockComment,
  SingleQuote,
  DoubleQuote,
  BacktickQuote,
  BracketQuote,
  DollarQuote,
  AlternativeQuote,
  RawOrNCharString,
  HexOrBitString,
  YdbMultiLineString,
};

struct LexerLineState {
  LexerLineMode mode = LexerLineMode::Normal;
  std::uint32_t commentDepth = 0;
  bool escapesEnabled = false;
  bool doubleClose = true;
  bool keepDoubledQuote = false;
  bool nestedComments = false;
  bool pendingStringContinuation = false;
  char altQuoteClose = 0;
  char stringPrefix = 0;
  std::string dollarTag;

  bool isNormal() const noexcept {
    return mode == LexerLineMode::Normal && commentDepth == 0 && !pendingStringContinuation;
  }

  bool operator==(const LexerLineState &other) const noexcept {
    return mode == other.mode && commentDepth == other.commentDepth &&
           escapesEnabled == other.escapesEnabled &&
           doubleClose == other.doubleClose &&
           keepDoubledQuote == other.keepDoubledQuote &&
           nestedComments == other.nestedComments &&
           pendingStringContinuation == other.pendingStringContinuation &&
           altQuoteClose == other.altQuoteClose &&
           stringPrefix == other.stringPrefix &&
           dollarTag == other.dollarTag;
  }

  bool operator!=(const LexerLineState &other) const noexcept {
    return !(*this == other);
  }
};

struct IncrementalLexStats {
  std::size_t totalLines = 0;
  std::size_t reusedLines = 0;
  std::size_t relexedLines = 0;
  std::size_t convergedLine = 0;
  bool fullFallback = false;
};

struct IncrementalLexResult {
  std::vector<Token> tokens;
  std::vector<Diagnostic> diagnostics;
  std::optional<std::size_t> unfinishedIdentifier;
  IncrementalLexStats stats;
};

class IncrementalLexerSession {
public:
  IncrementalLexerSession() = default;

  // Initializes the session from a full SQL source buffer.
  IncrementalLexStats reset(Dialect dialect,
                            LanguageOptions options,
                            std::string_view source,
                            bool opaqueComments = false,
                            bool recoverSymbols = false);

  // Applies a half-open UTF-8 byte edit [editStart, oldEnd) -> newText against
  // the previous source. `updatedSource` must match the edited document text.
  IncrementalLexStats applyEdit(std::size_t editStart,
                                std::size_t oldEnd,
                                std::string_view newText,
                                std::string_view updatedSource);

  // Convenience overload returning a snapshot result alongside reuse stats.
  IncrementalLexResult applyEditWithTokens(std::size_t editStart,
                                           std::size_t oldEnd,
                                           std::string_view newText,
                                           std::string_view updatedSource);

  const std::vector<Token> &tokens() const noexcept { return tokens_; }
  const std::vector<Diagnostic> &diagnostics() const noexcept { return diagnostics_; }
  const std::optional<std::size_t> &unfinishedIdentifier() const noexcept {
    return unfinishedIdentifier_;
  }
  std::size_t lineCount() const noexcept { return lines_.size(); }
  const LexerLineState &lineEndState(std::size_t lineIndex) const {
    return lines_.at(lineIndex).endState;
  }
  const IncrementalLexStats &lastStats() const noexcept { return lastStats_; }

  // Advances `entryState` across a single line without mutating caller state.
  static LexerLineState scanLineState(std::string_view lineText,
                                      const LexerLineState &entryState,
                                      Dialect dialect,
                                      const LanguageOptions &options);

private:
  struct LineEntry {
    std::size_t begin = 0;
    std::size_t end = 0; // exclusive, includes trailing '\n' when present
    LexerLineState endState;
    std::size_t tokenBegin = 0; // index into tokens_
    std::size_t tokenCount = 0; // tokens starting on this line (excluding End)
    bool hasDiagnostic = false;
  };

  void splitRangeIntoLines(std::string_view text,
                           std::size_t baseOffset,
                           bool includeTrailingEmpty,
                           std::vector<std::pair<std::size_t, std::size_t>> &out) const;
  std::size_t findLineForOffset(std::size_t offset) const noexcept;
  void lexSpanInto(std::string_view fullSource,
                   std::size_t spanBegin,
                   std::size_t spanEnd,
                   std::vector<Token> &outTokens,
                   std::vector<Diagnostic> &outDiagnostics,
                   std::optional<std::size_t> &outUnfinished) const;
  bool needsStatementBoundaryExpansion() const noexcept;
  bool requiresFullFallback(std::string_view spanText) const noexcept;
  std::size_t expandStartForStatementState(std::string_view updatedSource,
                                           std::size_t startLine) const;
  void assignLineTokenRanges(std::size_t firstLine,
                             std::size_t lastLine,
                             std::size_t tokenOffset,
                             std::size_t tokenCount);
  IncrementalLexStats rebuildFull(std::string_view source, bool fullFallback);

  Dialect dialect_ = static_cast<Dialect>(0);
  LanguageOptions options_{};
  bool opaqueComments_ = false;
  bool recoverSymbols_ = false;
  std::size_t sourceSize_ = 0;
  std::vector<LineEntry> lines_;
  std::vector<Token> tokens_;
  std::vector<Diagnostic> diagnostics_;
  std::optional<std::size_t> unfinishedIdentifier_;
  std::optional<std::size_t> firstDiagnosticLine_;
  IncrementalLexStats lastStats_;
};

} // namespace quesail::sql::compiler
