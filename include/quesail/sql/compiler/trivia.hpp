// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "source.hpp"
#include <cstddef>
#include <vector>

namespace quesail::sql::compiler {

struct Compilation;

struct TriviaSpan {
  SourceRange range{};
  bool blockComment = false;      // /* ... */ vs -- / #
  bool trailingOnSameLine = false;
  std::size_t blankLinesBefore = 0;
};

struct TriviaAttachment {
  std::vector<TriviaSpan> leading;
  std::vector<TriviaSpan> trailing;
};

class TriviaIndex {
public:
  static TriviaIndex build(const SourceBuffer &source, const std::vector<Token> &tokens);

  TriviaAttachment triviaFor(SourceRange range) const;
  std::vector<TriviaSpan> innerComments(SourceRange range) const;
  const std::vector<TriviaSpan> &eofComments() const noexcept { return eofComments_; }
  std::size_t commentCount() const noexcept { return comments_.size(); }
  bool empty() const noexcept { return comments_.empty(); }

private:
  struct AnchoredToken {
    SourceRange range{};
    bool isDelimiter = false;
    std::vector<TriviaSpan> leading;
    std::vector<TriviaSpan> trailing;
  };

  std::vector<TriviaSpan> comments_;
  std::vector<AnchoredToken> anchors_;
  std::vector<TriviaSpan> eofComments_;
};

TriviaIndex buildTriviaIndex(const Compilation &compilation);

} // namespace quesail::sql::compiler
